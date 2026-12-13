#include "pr/credential.h"
#include "pr/credential_memory.h"
#include "pr/credential_select.h"
#include "pr/string.h"

#include "tools/harness/test.h"

extern "C" int prTestCredentialCApi(void);

namespace pr_impl {

namespace {

using namespace pr;

// Returns the secret for `account`, or "<status name>" if it cannot be read.
String secretOf(PrCredentialStore* store, PrStringView account) {
    PrTextBuffer out = {};
    PrStatus status = prCredentialStoreRead(store, account, &out);
    String text = status == PrStatus_Ok ? String(prTextBufferView(&out)) : String("<not read>");
    prTextBufferReset(&out);
    return text;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the selector names the stores, and makes one by its backend") {
    const PrBackendInterface* interface = prCredentialSelectInterface();
    CHECK(prBackendFromName(interface, "MEMORY") == PrCredentialBackend_Memory);
    CHECK(prBackendIsBuilt(interface, PrCredentialBackend_Memory));
    PrCredentialStore* store = prCredentialStoreCreate(PrCredentialBackend_Memory, "service");
    CHECK(store != nullptr);
    prCredentialStoreDestroy(store);
}

TEST_CASE("a store in memory keeps, replaces and removes secrets by account") {
    PrCredentialStore* store = prCredentialMemoryCreate();
    CHECK(secretOf(store, "user@example.com") == "<not read>");
    CHECK(prCredentialStoreWrite(store, "user@example.com", "first") == PrStatus_Ok);
    CHECK(prCredentialStoreWrite(store, "other@example.com", "pass") == PrStatus_Ok);
    CHECK(secretOf(store, "user@example.com") == "first");
    CHECK(prCredentialStoreWrite(store, "user@example.com", "second") == PrStatus_Ok);
    CHECK(secretOf(store, "user@example.com") == "second");
    CHECK(prCredentialStoreRemove(store, "user@example.com") == PrStatus_Ok);
    CHECK(prCredentialStoreRemove(store, "user@example.com") == PrStatus_NotFound);
    CHECK(secretOf(store, "user@example.com") == "<not read>");
    CHECK(secretOf(store, "other@example.com") == "pass");
    prCredentialStoreDestroy(store);
}

TEST_CASE("a store in memory keeps each secret apart as it holds more, and as it lets some go") {
    PrCredentialStore* store = prCredentialMemoryCreate();
    for (uint32_t i = 0; i < 100; ++i)
        REQUIRE(prCredentialStoreWrite(store, format("account{}", i), format("secret{}", i)) == PrStatus_Ok);
    for (uint32_t i = 0; i < 100; i += 3)
        REQUIRE(prCredentialStoreRemove(store, format("account{}", i)) == PrStatus_Ok);
    for (uint32_t i = 0; i < 100; ++i)
        CHECK(secretOf(store, format("account{}", i)) == (i % 3 == 0 ? String("<not read>") : format("secret{}", i)));
    prCredentialStoreDestroy(store);
}

TEST_CASE("credential's public headers compile as C") {
    CHECK(prTestCredentialCApi() == 0);
}
