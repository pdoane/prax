// The selector for lib/dns's backends: it reports which resolvers the build includes, and creates a resolver with a
// chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/dns.h"
#include "pr/http.h"
#include "pr/net.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The resolvers. Default uses the backend that the PR_BACKEND_DNS environment variable names (pr/backend.h), or, if the
// variable is unset or empty, the platform's resolver.
enum {
    PrDnsResolverBackend_Default,
    PrDnsResolverBackend_Apple,     // DNS Service Discovery, on Apple platforms
    PrDnsResolverBackend_Windows,   // the DNS Client service, on Windows
    PrDnsResolverBackend_Posix,     // the C library's resolver
    PrDnsResolverBackend_Android,   // the system's resolver, on Android
    PrDnsResolverBackend_Https,     // a DNS-over-HTTPS server (RFC 8484)
    PrDnsResolverBackend_Count,
};
typedef uint8_t PrDnsResolverBackend;

// What a resolver needs: the network on whose loop its answers arrive and, for DNS over HTTPS, the HTTP client that
// carries its queries and the server's URL. Each must outlive the resolver.
typedef struct PrDnsResolverDesc {
    PrNet* net;
    PrHttp* PR_NULLABLE http;
    PrStringView url;
} PrDnsResolverDesc;

// Returns the descriptor of the resolvers (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prDnsResolverSelectInterface(void);

// Creates a resolver with `backend`. Returns null if the build does not include the backend, if the backend cannot run
// on this platform, or if the backend is Https and `desc` has no HTTP client or URL. For Default, it also returns null
// if PR_BACKEND_DNS names a backend that is unknown or not built (prBackendFromEnvironment).
PrDnsResolver* PR_NULLABLE prDnsResolverCreate(PrDnsResolverBackend backend, const PrDnsResolverDesc* desc);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
