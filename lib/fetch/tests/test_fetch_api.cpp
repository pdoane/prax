#include "pr/fetch_api.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestFetchApiCApi(void);

namespace pr_impl {

using namespace pr;

namespace {

// The value that get(name) gives, or "(null)" for none.
String valueOf(const PrFetchHeaders* headers, PrStringView name) {
    PrRawString value = prRawStringNull();
    prFetchHeadersValue(headers, name, &value);
    String text = prRawStringIsNull(&value) ? String("(null)") : String(prRawStringView(&value));
    prRawStringReset(&value);
    return text;
}

// The sorted and combined list, as "name: value" lines.
String sortedOf(PrFetchHeaders* headers) {
    uint32_t count = 0;
    const PrFetchHeader* sorted = prFetchHeadersSorted(headers, &count);
    String text;
    for (uint32_t i = 0; i < count; ++i)
        text.append(sorted[i].name).append(": ").append(sorted[i].value).append('\n');
    return text;
}

// The request that `url` and `init` make, or null with the error.
PrFetchRequest* PR_NULLABLE requestOf(PrStringView url, const PrFetchRequestInit& init, String* error = nullptr) {
    PrFetchRequest* request = nullptr;
    PrStringView message = {};
    prFetchRequestCreate(nullptr, url, "https://example.org/page", &init, &request, &message);
    if (error != nullptr)
        *error = String(message);
    return request;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("fetch api: the public header compiles as C") {
    CHECK(prTestFetchApiCApi() == 0);
}

TEST_CASE("fetch api: headers combine values by name, keep the first name's case, and sort by lowercase name") {
    PrFetchHeaders* headers = prFetchHeadersCreate(PrFetchHeadersGuard_None);
    CHECK(prFetchHeadersAppend(headers, "X-B", " two ") == PrStatus_Ok);
    CHECK(prFetchHeadersAppend(headers, "x-a", "one") == PrStatus_Ok);
    CHECK(prFetchHeadersAppend(headers, "x-b", "three") == PrStatus_Ok);
    CHECK(valueOf(headers, "X-b") == "two, three");
    CHECK(valueOf(headers, "x-c") == "(null)");
    uint32_t count = 0;
    const PrFetchHeader* list = prFetchHeadersList(headers, &count);
    REQUIRE(count == 3);
    CHECK(String(list[2].name) == "X-B");
    CHECK(sortedOf(headers) == "x-a: one\nx-b: two, three\n");
    CHECK(prFetchHeadersSet(headers, "x-B", "four") == PrStatus_Ok);
    CHECK(sortedOf(headers) == "x-a: one\nx-b: four\n");
    CHECK(prFetchHeadersDelete(headers, "X-A") == PrStatus_Ok);
    bool has = true;
    CHECK(prFetchHeadersHas(headers, "x-a", &has) == PrStatus_Ok);
    CHECK(!has);
    prFetchHeadersRelease(headers);
}

TEST_CASE("fetch api: Set-Cookie keeps each value in the sorted list, in order, and getSetCookie lists them") {
    PrFetchHeaders* headers = prFetchHeadersCreate(PrFetchHeadersGuard_None);
    prFetchHeadersAppend(headers, "Set-Cookie", "a=1");
    prFetchHeadersAppend(headers, "Accept", "*/*");
    prFetchHeadersAppend(headers, "set-cookie", "b=2");
    CHECK(sortedOf(headers) == "accept: */*\nset-cookie: a=1\nset-cookie: b=2\n");
    REQUIRE(prFetchHeadersSetCookieCount(headers) == 2);
    CHECK(String(prFetchHeadersSetCookie(headers, 1)) == "b=2");
    prFetchHeadersRelease(headers);
}

TEST_CASE("fetch api: an invalid name or value is Syntax, and immutable headers refuse every change") {
    PrFetchHeaders* headers = prFetchHeadersCreate(PrFetchHeadersGuard_None);
    CHECK(prFetchHeadersAppend(headers, "bad name", "v") == PrStatus_Syntax);
    CHECK(prFetchHeadersAppend(headers, "name", "a\nb") == PrStatus_Syntax);
    PrRawString value = prRawStringNull();
    CHECK(prFetchHeadersValue(headers, "bad name", &value) == PrStatus_Syntax);
    prFetchHeadersRelease(headers);
    PrFetchHeaders* immutable = prFetchHeadersCreate(PrFetchHeadersGuard_Immutable);
    CHECK(prFetchHeadersAppend(immutable, "x", "1") == PrStatus_ReadOnly);
    CHECK(prFetchHeadersDelete(immutable, "x") == PrStatus_ReadOnly);
    prFetchHeadersRelease(immutable);
}

TEST_CASE("fetch api: guards ignore forbidden headers, and a no-cors request's keep only safelisted ones") {
    PrFetchHeaders* request = prFetchHeadersCreate(PrFetchHeadersGuard_Request);
    CHECK(prFetchHeadersAppend(request, "Host", "example.org") == PrStatus_Ok);
    CHECK(prFetchHeadersAppend(request, "X-Ok", "1") == PrStatus_Ok);
    CHECK(sortedOf(request) == "x-ok: 1\n");
    prFetchHeadersRelease(request);
    PrFetchHeaders* response = prFetchHeadersCreate(PrFetchHeadersGuard_Response);
    prFetchHeadersAppend(response, "Set-Cookie", "a=1");
    CHECK(prFetchHeadersSetCookieCount(response) == 0);
    prFetchHeadersRelease(response);
    PrFetchHeaders* noCors = prFetchHeadersCreate(PrFetchHeadersGuard_RequestNoCors);
    prFetchHeadersAppend(noCors, "Accept", "text/html");
    prFetchHeadersAppend(noCors, "X-Custom", "1");
    prFetchHeadersAppend(noCors, "Content-Type", "application/json");
    CHECK(sortedOf(noCors) == "accept: text/html\n");
    prFetchHeadersRelease(noCors);
}

TEST_CASE("fetch api: a request resolves its URL, normalizes its method, and refuses what it cannot be") {
    PrFetchRequest* request = requestOf("other?q", {.hasMethod = true, .method = "post"});
    REQUIRE(request != nullptr);
    CHECK(String(prFetchRequestUrl(request)) == "https://example.org/other?q");
    CHECK(String(prFetchRequestMethod(request)) == "POST");
    CHECK(String(prFetchRequestReferrer(request)) == "about:client");
    CHECK(prFetchRequestMode(request) == PrFetchMode_Cors);
    prFetchRequestRelease(request);
    String error;
    CHECK(requestOf("https://user:pass@example.org/", {}, &error) == nullptr);
    CHECK(!error.isEmpty());
    CHECK(requestOf("https://example.org/", {.hasMethod = true, .method = "CONNECT"}) == nullptr);
    CHECK(requestOf("https://example.org/", {.hasMode = true, .mode = PrFetchMode_Navigate}) == nullptr);
    CHECK(requestOf("https://example.org/", {.hasCache = true, .cache = PrFetchCache_OnlyIfCached}) == nullptr);
    CHECK(requestOf("https://example.org/", {
        .hasMethod = true,
        .method = "PUT",
        .hasMode = true,
        .mode = PrFetchMode_NoCors,
    }) == nullptr);
}

TEST_CASE("fetch api: a request's body sets its Content-Type, a GET has none, and taking one uses the source's") {
    PrFetchBodyInit text = {.kind = PrFetchBodyKind_Text, .bytes = prStringBytes("hi"), .blob = nullptr};
    CHECK(requestOf("https://example.org/", {.hasBody = true, .body = text}) == nullptr);
    PrFetchRequest* post = requestOf("https://example.org/", {
        .hasBody = true,
        .body = text,
        .hasMethod = true,
        .method = "POST",
    });
    REQUIRE(post != nullptr);
    CHECK(valueOf(prFetchRequestHeaders(post), "content-type") == "text/plain;charset=UTF-8");
    PrFetchRequest* copy = nullptr;
    PrStringView error = {};
    CHECK(prFetchRequestCreate(post, {}, {}, nullptr, &copy, &error) == PrStatus_Ok);
    CHECK(prFetchBodyIsUsed(prFetchRequestBody(post)));
    PrByteView bytes = {};
    CHECK(prFetchBodyConsume(prFetchRequestBody(copy), &bytes) == PrStatus_Ok);
    CHECK(prStringFromBytes(bytes) == "hi");
    CHECK(prFetchBodyConsume(prFetchRequestBody(copy), &bytes) == PrStatus_InvalidState);
    PrFetchRequest* again = nullptr;
    CHECK(prFetchRequestCreate(post, {}, {}, nullptr, &again, &error) == PrStatus_InvalidData);
    prFetchRequestRelease(copy);
    prFetchRequestRelease(post);
}

TEST_CASE("fetch api: a referrer of another origin is the client's, and the empty one is none") {
    PrFetchRequest* other = requestOf("https://example.org/", {.hasReferrer = true, .referrer = "https://a.test/"});
    CHECK(String(prFetchRequestReferrer(other)) == "about:client");
    prFetchRequestRelease(other);
    PrFetchRequest* same = requestOf("https://example.org/", {.hasReferrer = true, .referrer = "/from"});
    CHECK(String(prFetchRequestReferrer(same)) == "https://example.org/from");
    prFetchRequestRelease(same);
    PrFetchRequest* none = requestOf("https://example.org/", {.hasReferrer = true, .referrer = ""});
    CHECK(String(prFetchRequestReferrer(none)).isEmpty());
    prFetchRequestRelease(none);
}

TEST_CASE("fetch api: a response's status is in range, a null body status has no body, and clone copies") {
    PrFetchResponse* response = nullptr;
    PrStringView error = {};
    PrFetchResponseInit badStatus = {.hasStatus = true, .status = 99};
    CHECK(prFetchResponseCreate(nullptr, &badStatus, &response, &error) == PrStatus_OutOfRange);
    PrFetchBodyInit json = {.kind = PrFetchBodyKind_Json, .bytes = prStringBytes("{}"), .blob = nullptr};
    PrFetchResponseInit noContent = {.hasStatus = true, .status = 204};
    CHECK(prFetchResponseCreate(&json, &noContent, &response, &error) == PrStatus_InvalidData);
    PrFetchResponseInit badText = {.hasStatusText = true, .statusText = "a\nb"};
    CHECK(prFetchResponseCreate(nullptr, &badText, &response, &error) == PrStatus_InvalidData);
    PrFetchResponseInit created = {.hasStatus = true, .status = 201, .hasStatusText = true, .statusText = "Made"};
    REQUIRE(prFetchResponseCreate(&json, &created, &response, &error) == PrStatus_Ok);
    CHECK(String(prFetchResponseTypeName(response)) == "default");
    CHECK(prFetchResponseStatus(response) == 201);
    CHECK(valueOf(prFetchResponseHeaders(response), "content-type") == "application/json");
    PrFetchResponse* clone = nullptr;
    REQUIRE(prFetchResponseClone(response, &clone) == PrStatus_Ok);
    PrByteView bytes = {};
    CHECK(prFetchBodyConsume(prFetchResponseBody(clone), &bytes) == PrStatus_Ok);
    CHECK(prStringFromBytes(bytes) == "{}");
    CHECK(!prFetchBodyIsUsed(prFetchResponseBody(response)));
    prFetchResponseRelease(clone);
    prFetchResponseRelease(response);
    PrFetchResponse* failed = prFetchResponseCreateError();
    CHECK(String(prFetchResponseTypeName(failed)) == "error");
    CHECK(prFetchHeadersGuard(prFetchResponseHeaders(failed)) == PrFetchHeadersGuard_Immutable);
    prFetchResponseRelease(failed);
}

TEST_CASE("fetch api: a fetch's result makes a response with immutable headers, and an opaque one has no body") {
    PrFetchHeader header = {.name = "Content-Type", .value = "text/plain"};
    PrFetchResult result = {};
    result.status = PrStatus_Ok;
    result.responseStatus = 200;
    result.url = "https://example.org/a";
    result.headers = &header;
    result.headerCount = 1;
    result.body = prStringBytes("body");
    PrFetchResponse* basic = prFetchResponseCreateFromResult(&result);
    CHECK(String(prFetchResponseTypeName(basic)) == "basic");
    CHECK(String(prFetchResponseUrl(basic)) == "https://example.org/a");
    CHECK(prFetchHeadersAppend(prFetchResponseHeaders(basic), "x", "1") == PrStatus_ReadOnly);
    CHECK(!prFetchBodyIsNull(prFetchResponseBody(basic)));
    prFetchResponseRelease(basic);
    result.type = PrFetchResponseType_Opaque;
    PrFetchResponse* opaque = prFetchResponseCreateFromResult(&result);
    CHECK(String(prFetchResponseTypeName(opaque)) == "opaque");
    CHECK(prFetchBodyIsNull(prFetchResponseBody(opaque)));
    prFetchResponseRelease(opaque);
}

TEST_CASE("fetch api: each enumeration's names round-trip, and other names are refused") {
    PrFetchCache cache = PrFetchCache_Default;
    CHECK(prFetchCacheFromName("only-if-cached", &cache));
    CHECK(String(prFetchCacheName(cache)) == "only-if-cached");
    PrFetchMode mode = PrFetchMode_Cors;
    CHECK(!prFetchModeFromName("CORS", &mode));
    PrFetchReferrerPolicy policy = PrFetchReferrerPolicy_UnsafeUrl;
    CHECK(prFetchReferrerPolicyFromName("", &policy));
    CHECK(policy == PrFetchReferrerPolicy_Default);
}
