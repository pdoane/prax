// Microsoft 365 mail (pr/mail_microsoft.h).

#include "pr/mail_microsoft.h"

#include "pr/url_percent.h"

namespace pr_impl {

namespace {

// Appends the endpoint of `tenant` that ends with `path`. The tenant, which the user enters, is one path segment, so
// what would end it, such as / ? #, is percent-encoded.
void appendEndpoint(PrTextBuffer* out, PrStringView tenant, PrStringView path) {
    prTextBufferAppend(out, "https://login.microsoftonline.com/");
    size_t size = prUrlPercentEncode(tenant, PrUrlPercentEncodeSet_Component, nullptr, 0);
    size_t at = out->size;
    prTextBufferResize(out, at + size);
    prUrlPercentEncode(tenant, PrUrlPercentEncodeSet_Component, out->data + at, size);
    prTextBufferAppend(out, path);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prMailMicrosoftEndpoints(PrStringView tenant, PrTextBuffer* device, PrTextBuffer* token) {
    appendEndpoint(device, tenant, "/oauth2/v2.0/devicecode");
    appendEndpoint(token, tenant, "/oauth2/v2.0/token");
}
