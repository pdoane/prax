// The Apple platform resolver: DNS Service Discovery (dns_sd.h), which queries the servers that the system chooses for
// each name, including those of a VPN or of the interface that reaches the name.

#pragma once

#include "pr/base.h"
#include "pr/dns.h"
#include "pr/net.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a resolver whose answers arrive on `net`'s loop. The network must outlive the resolver. A name that does not
// exist is answered as having no records of the type (None rather than NoName), because the service distinguishes the
// two only for some names.
PrDnsResolver* prDnsAppleCreate(PrNet* net);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
