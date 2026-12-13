#include "pr/credential_windows.h"
#include "pr/random.h"
#include "pr/string.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace pr;

// A separate account for each run, which the test removes, so that runs never share a credential.
String uniqueAccount() {
    uint8_t random[8];
    prRandomBytes(random, sizeof(random));
    String account("credential-test-");
    for (uint8_t byte : random)
        account.append("0123456789abcdef"[byte & 15]);
    return account;
}

constexpr PrStringView kService = "dev.prax.credential.tests";

} // namespace

} // namespace pr_impl

using namespace pr;
using namespace pr_impl;

TEST_CASE("the Credential Manager keeps, replaces and removes a generic credential, which outlives its store") {
    String account = uniqueAccount();
    PrCredentialStore* store = prCredentialWindowsCreate(kService);
    REQUIRE(store != nullptr);
    PrTextBuffer secret = {};
    CHECK(prCredentialStoreRead(store, account.view(), &secret) == PrStatus_NotFound);
    REQUIRE(prCredentialStoreWrite(store, account.view(), "first") == PrStatus_Ok);
    CHECK(prCredentialStoreWrite(store, account.view(), "caf\xC3\xA9") == PrStatus_Ok);
    prCredentialStoreDestroy(store);

    store = prCredentialWindowsCreate(kService);
    CHECK(prCredentialStoreRead(store, account.view(), &secret) == PrStatus_Ok);
    CHECK(prTextBufferView(&secret) == "caf\xC3\xA9");
    CHECK(prCredentialStoreRemove(store, account.view()) == PrStatus_Ok);
    CHECK(prCredentialStoreRemove(store, account.view()) == PrStatus_NotFound);
    prCredentialStoreDestroy(store);
    prTextBufferReset(&secret);
}

TEST_CASE("the Credential Manager keeps a secret as long as it allows, and refuses a longer one") {
    String account = uniqueAccount();
    PrCredentialStore* store = prCredentialWindowsCreate(kService);
    REQUIRE(store != nullptr);
    String longest;
    for (uint32_t i = 0; i < kPrCredentialWindowsMaxSecret; ++i)
        longest.append(char('a' + i % 26));
    REQUIRE(prCredentialStoreWrite(store, account.view(), longest.view()) == PrStatus_Ok);
    longest.append('z');
    CHECK(prCredentialStoreWrite(store, account.view(), longest.view()) == PrStatus_Io);
    PrTextBuffer secret = {};
    CHECK(prCredentialStoreRead(store, account.view(), &secret) == PrStatus_Ok);
    CHECK(secret.size == kPrCredentialWindowsMaxSecret);
    CHECK(prCredentialStoreRemove(store, account.view()) == PrStatus_Ok);
    prCredentialStoreDestroy(store);
    prTextBufferReset(&secret);
}

TEST_CASE("the Credential Manager refuses names that are not UTF-8") {
    CHECK(prCredentialWindowsCreate("\xFF") == nullptr);
    PrCredentialStore* store = prCredentialWindowsCreate(kService);
    REQUIRE(store != nullptr);
    PrTextBuffer secret = {};
    CHECK(prCredentialStoreRead(store, "\xFF", &secret) == PrStatus_NotFound);
    CHECK(prCredentialStoreWrite(store, "\xFF", "secret") == PrStatus_Io);
    CHECK(prCredentialStoreRemove(store, "\xFF") == PrStatus_NotFound);
    prCredentialStoreDestroy(store);
}
