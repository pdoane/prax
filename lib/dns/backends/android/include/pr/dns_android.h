// The Android resolver: the system's resolver (android_res_nsend), which queries the servers of the network that the
// process uses, run on threads that the resolver owns.

#pragma once

#include "pr/base.h"
#include "pr/dns.h"
#include "pr/net.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a resolver whose answers arrive on `net`'s loop. The network must outlive the resolver. Returns null if the
// program cannot create threads.
PrDnsResolver* PR_NULLABLE prDnsAndroidCreate(PrNet* net);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
