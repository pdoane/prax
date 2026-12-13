// The interface that DNS resolver backends implement. Callers use pr/dns.h, whose functions call these. Only backends
// include this header.

#pragma once

#include "pr/base.h"
#include "pr/dns.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The function table of a resolver backend, at the start of the backend's state. `destroyFn` implements
// prDnsResolverDestroy, and `queryCreateFn` implements prDnsQueryCreate. `queryCreateFn` must deliver every answer
// later, on the network's loop, including the InvalidName answer for an invalid name.
struct PrDnsResolver {
    void (*destroyFn)(PrDnsResolver* resolver);
    void (*queryCreateFn)(PrDnsResolver* resolver, const PrDnsQueryDesc* desc, PrDnsQuery* PR_NULLABLE* PR_NONNULL out);
};

// The function table of a query backend, at the start of the backend's state. `destroyFn` implements prDnsQueryDestroy.
struct PrDnsQuery {
    void (*destroyFn)(PrDnsQuery* query);
};

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
