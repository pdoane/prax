#include "pr/mail_microsoft.h"
#include "pr/text_buffer.h"

#include "tools/harness/test.h"

using namespace pr_impl;

TEST_SUITE_BEGIN("mail microsoft");

TEST_CASE("Microsoft's endpoints are those of the tenant") {
    PrTextBuffer device = {};
    PrTextBuffer token = {};
    prMailMicrosoftEndpoints("contoso.com", &device, &token);
    CHECK(prTextBufferView(&device) == "https://login.microsoftonline.com/contoso.com/oauth2/v2.0/devicecode");
    CHECK(prTextBufferView(&token) == "https://login.microsoftonline.com/contoso.com/oauth2/v2.0/token");
    // A tenant is one segment of the path, whatever the user typed.
    prTextBufferClear(&device);
    prTextBufferClear(&token);
    prMailMicrosoftEndpoints("a/../b?c#d", &device, &token);
    CHECK(prTextBufferView(&token) == "https://login.microsoftonline.com/a%2F..%2Fb%3Fc%23d/oauth2/v2.0/token");
    prTextBufferReset(&device);
    prTextBufferReset(&token);
}

TEST_SUITE_END();
