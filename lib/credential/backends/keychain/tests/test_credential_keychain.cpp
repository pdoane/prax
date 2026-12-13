#include "pr/credential_keychain.h"
#include "pr/random.h"
#include "pr/string.h"

#include "tools/harness/test.h"

using namespace pr;

TEST_CASE("the Keychain keeps, replaces and removes a generic password, which outlives its store") {
    // A separate account for each run, which the test removes, so that runs never share a Keychain item.
    uint8_t random[8];
    prRandomBytes(random, sizeof(random));
    String account("credential-test-");
    for (uint8_t byte : random)
        account.append("0123456789abcdef"[byte & 15]);
    PrStringView service = "dev.prax.credential.tests";

    PrCredentialStore* store = prCredentialKeychainCreate(service);
    PrTextBuffer secret = {};
    CHECK(prCredentialStoreRead(store, account.view(), &secret) == PrStatus_NotFound);
    REQUIRE(prCredentialStoreWrite(store, account.view(), "first") == PrStatus_Ok);
    CHECK(prCredentialStoreWrite(store, account.view(), "caf\xC3\xA9") == PrStatus_Ok);
    prCredentialStoreDestroy(store);

    store = prCredentialKeychainCreate(service);
    CHECK(prCredentialStoreRead(store, account.view(), &secret) == PrStatus_Ok);
    CHECK(prTextBufferView(&secret) == "caf\xC3\xA9");
    CHECK(prCredentialStoreRemove(store, account.view()) == PrStatus_Ok);
    CHECK(prCredentialStoreRemove(store, account.view()) == PrStatus_NotFound);
    prCredentialStoreDestroy(store);
    prTextBufferReset(&secret);
}
