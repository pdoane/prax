// The Windows platform resolver: the DNS Client service (DnsQueryEx in windns.h), which queries the servers that the
// system chooses for each name, and answers from its cache.

#pragma once

#include "pr/base.h"
#include "pr/dns.h"
#include "pr/net.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a resolver whose answers arrive on `net`'s loop. The network must outlive the resolver. The service parses
// records into forms of its own, so an answer holds only records of the types that pr/dns.h parses, and the CNAMEs that
// led to them.
PrDnsResolver* prDnsWindowsCreate(PrNet* net);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
