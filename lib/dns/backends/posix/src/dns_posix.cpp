// The POSIX resolver (dns_posix.h).

#include "pr/dns_posix.h"

#include "dns/backends/shared/src/dns_shared_blocking.h"

#include <arpa/nameser.h>
#include <netinet/in.h>
#include <resolv.h>

namespace pr_impl {

namespace {

int exchange(PrByteView asked, uint8_t* answer, uint32_t capacity) {
    struct __res_state state {};
    if (res_ninit(&state) != 0)
        return -1;
    int size = res_nsend(&state, asked.data, int(asked.size), answer, int(capacity));
#if defined(__APPLE__)
    // Apple's resolver allocates in res_ninit what only res_ndestroy frees.
    res_ndestroy(&state);
#else
    res_nclose(&state);
#endif
    return size;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrDnsResolver* PR_NULLABLE prDnsPosixCreate(PrNet* net) {
    return dnsBlockingResolverCreate(net, exchange);
}
