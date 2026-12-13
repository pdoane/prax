// The DNS-over-HTTPS resolver (RFC 8484): each query POSTs a DNS message to the server's URL, and the answer is the DNS
// message in the response. The server sees the names that the resolver looks up; the network in between sees only a
// connection to the server.

#pragma once

#include "pr/base.h"
#include "pr/dns.h"
#include "pr/http.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What a DNS-over-HTTPS resolver sends its queries through: an HTTP client, which must outlive it, and on whose
// network's loop it runs (prHttpNet).
typedef struct PrDnsHttpsDesc {
    PrHttp* http;
    PrStringView url;           // the server's https: query URL, such as https://dns.example/dns-query
} PrDnsHttpsDesc;

// Creates a resolver that queries the server at `desc->url`. A response other than a 200 with a DNS message is answered
// with Server, and a failed request with Network.
PrDnsResolver* prDnsHttpsCreate(const PrDnsHttpsDesc* desc);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
