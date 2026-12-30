// The Android resolver (dns_android.h).

#include "pr/dns_android.h"

#include "dns/backends/shared/src/dns_shared_blocking.h"

#include <android/multinetwork.h>

namespace pr_impl {

namespace {

int exchange(PrByteView asked, uint8_t* answer, uint32_t capacity) {
    int socket = android_res_nsend(NETWORK_UNSPECIFIED, asked.data, asked.size, 0);
    if (socket < 0)
        return -1;
    // The call waits for the answer, and closes the socket.
    int code = 0;
    return android_res_nresult(socket, &code, answer, capacity);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrDnsResolver* PR_NULLABLE prDnsAndroidCreate(PrNet* net) {
    return dnsBlockingResolverCreate(net, exchange);
}
