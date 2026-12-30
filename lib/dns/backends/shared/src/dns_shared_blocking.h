// Code shared by resolvers whose system sends a DNS message with a call that blocks until the answer: the threads that
// make the calls, and the queries that wait for them.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/dns.h"
#include "pr/net.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Sends the DNS message `asked` to the system's servers and waits for the answer, which it writes to the `capacity`
// bytes at `answer`. Returns the answer's size, or a negative number if none came. Called from several threads at once.
using DnsExchangeFn = int (*)(PrByteView asked, uint8_t* answer, uint32_t capacity);

// Creates a resolver that asks through `exchange`, on threads that it owns, and whose answers arrive on `net`'s loop.
// The network must outlive the resolver. Returns null if the program cannot create threads.
PrDnsResolver* PR_NULLABLE dnsBlockingResolverCreate(PrNet* net, DnsExchangeFn exchange);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
