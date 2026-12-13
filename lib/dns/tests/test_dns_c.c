#include "pr/dns.h"
#include "pr/dns_select.h"

int prTestDnsCApi(void);

// The public headers compiled as C.
int prTestDnsCApi(void) {
    int result = !prDnsNameIsValid(PR_SV("example.com"));
    result |= prDnsNameIsValid(PR_SV("a..b"));
    result |= prBackendFromName(prDnsResolverSelectInterface(), PR_SV("https")) != PrDnsResolverBackend_Https;
    prDnsResolverDestroy(NULL);
    prDnsQueryDestroy(NULL);
    return result;
}
