#include "pr/url.h"

#include "tools/harness/test.h"

extern "C" int prTestUrlCApi(void);

namespace pr_impl {

namespace {

String text(PrStringView view) {
    return String(view);
}

String take(PrRawString value) {
    return String::adopt(value);
}

PrUrl* parse(const char* input) {
    PrUrl* url = nullptr;
    REQUIRE(prUrlCreate(input, nullptr, PrCharset_Utf8, &url) == PrStatus_Ok);
    return url;
}

String href(const PrUrl* url) {
    return take(prUrlSerialize(url, PrUrlSerialization_Whole));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the URL API compiles and links as C") {
    CHECK(prTestUrlCApi() == 0);
}

TEST_CASE("a URL's parameters stay live across href replacement") {
    PrUrl* url = parse("https://example.org/?a=1&a=2");
    PrUrlSearchParams* params = prUrlSearchParams(url);
    prUrlSearchParamsDelete(params, "a", "1");
    CHECK(text(prUrlQuery(url)) == "a=2");
    CHECK(prUrlSetComponent(url, PrUrlComponent_Href, "http://other.test/?b=3") == PrStatus_Ok);
    CHECK(prUrlSearchParams(url) == params);
    CHECK(text(prUrlSearchParamsNameAt(params, 0)) == "b");
    CHECK(text(prUrlSearchParamsGet(params, "b")) == "3");
    CHECK(prUrlSearchParamsGet(params, "c").data == nullptr);
    CHECK(prUrlSetComponent(url, PrUrlComponent_Href, "relative") == PrStatus_Syntax);
    CHECK(href(url) == "http://other.test/?b=3");
    prUrlSetComponent(url, PrUrlComponent_Search, "\n?query");
    prUrlSetComponent(url, PrUrlComponent_Hash, "\t#fragment");
    CHECK(text(prUrlQuery(url)) == "?query");
    CHECK(text(prUrlFragment(url)) == "#fragment");
    prUrlDestroy(url);
}

TEST_CASE("a query set as it is kept serializes, empty or null, and the pairs serialize in a charset") {
    PrUrl* url = parse("https://example.org/a?old#f");
    prUrlSetQuery(url, "");
    CHECK(href(url) == "https://example.org/a?#f");
    CHECK(prUrlSearchParamsSize(prUrlSearchParams(url)) == 0);
    prUrlSetQuery(url, "b=%E9");
    CHECK(href(url) == "https://example.org/a?b=%E9#f");
    CHECK(text(prUrlSearchParamsGet(prUrlSearchParams(url), "b")) == "\xEF\xBF\xBD");
    prUrlSetQuery(url, PrStringView{nullptr, 0});
    CHECK(href(url) == "https://example.org/a#f");
    prUrlDestroy(url);
    // A code point that the charset lacks is a numeric character reference, percent-encoded, and a space is a plus.
    PrUrlSearchParams* params = prUrlSearchParamsCreate();
    prUrlSearchParamsAppend(params, "n m", "\xC3\xA9\xE2\x82\xAC\xE3\x81\x82");
    CHECK(take(prUrlSearchParamsToString(params, PrCharset_Utf8)) == "n+m=%C3%A9%E2%82%AC%E3%81%82");
    CHECK(take(prUrlSearchParamsToString(params, PrCharset_Windows1252)) == "n+m=%E9%80%26%2312354%3B");
    prUrlSearchParamsDestroy(params);
}

TEST_CASE("URLSearchParams sorts names by UTF-16 code units") {
    // U+E000 sorts after U+10FFFF, because U+10FFFF's surrogates come first.
    PrUrl* url = parse("https://example.org/?%EE%80%80=1&%F4%8F%BF%BF=2&%F0%9F%98%80=3&z=4");
    prUrlSearchParamsSort(prUrlSearchParams(url));
    CHECK(text(prUrlQuery(url)) == "z=4&%F0%9F%98%80=3&%F4%8F%BF%BF=2&%EE%80%80=1");
    prUrlDestroy(url);
}

TEST_CASE("URL setters run the parser from their state") {
    PrUrl* url = parse("https://example.org:8080/a");
    prUrlSetComponent(url, PrUrlComponent_Host, "other.test:99x");
    CHECK(href(url) == "https://other.test:99/a");
    prUrlSetComponent(url, PrUrlComponent_Port, "443");
    CHECK(prUrlPort(url) == -1);
    prUrlSetComponent(url, PrUrlComponent_Protocol, "foo");
    CHECK(text(prUrlScheme(url)) == "https");
    prUrlSetComponent(url, PrUrlComponent_Pathname, "b/../c d");
    CHECK(text(prUrlPath(url)) == "/c%20d");
    prUrlDestroy(url);
}

TEST_CASE("a query is percent-encoded in the charset of the document that a URL is parsed for") {
    auto parsed = [](PrStringView input, PrCharset charset) {
        PrUrl* url = nullptr;
        REQUIRE(prUrlCreate(input, nullptr, charset, &url) == PrStatus_Ok);
        String result = String::adopt(prUrlSerialize(url, PrUrlSerialization_Whole));
        prUrlDestroy(url);
        return result;
    };
    CHECK(parsed("https://example.test/caf\xC3\xA9?caf\xC3\xA9#caf\xC3\xA9", PrCharset_Windows1252) ==
        "https://example.test/caf%C3%A9?caf%E9#caf%C3%A9");
    // A code point that the charset cannot encode is a numeric character reference.
    CHECK(parsed("https://example.test/?\xE4\xB8\xAD", PrCharset_Windows1252) == "https://example.test/?%26%2320013%3B");
    CHECK(parsed("https://example.test/?\xE4\xB8\xAD", PrCharset_Gbk) == "https://example.test/?%D6%D0");
    // A charset without an encoder encodes as UTF-8, and so do the queries of URLs that are not special and of ws.
    CHECK(parsed("https://example.test/?\xC3\xA9", PrCharset_Utf16Le) == "https://example.test/?%C3%A9");
    CHECK(parsed("custom:x?\xC3\xA9", PrCharset_Windows1252) == "custom:x?%C3%A9");
    CHECK(parsed("ws://example.test/?\xC3\xA9", PrCharset_Windows1252) == "ws://example.test/?%C3%A9");
    CHECK(parsed("https://example.test/?\xE3\x81\x82", PrCharset_Iso2022Jp) == "https://example.test/?%1B$B$%22%1B(B");
}

TEST_CASE("a host's public suffix and registrable domain follow the Public Suffix List") {
    struct Case {
        const char* host;
        const char* suffix;         // null for none
        const char* registrable;    // null for none
    };
    const Case cases[] = {
        {"com", "com", nullptr},
        {"example.com", "com", "example.com"},
        {"a.b.example.com", "com", "example.com"},
        {"example.co.uk", "co.uk", "example.co.uk"},
        // A label that no rule covers is a public suffix of its own.
        {"a.example.example", "example", "example.example"},
        // A wildcard rule (*.ck) and its exception (!www.ck).
        {"ck", "ck", nullptr},
        {"test.ck", "test.ck", nullptr},
        {"b.test.ck", "test.ck", "b.test.ck"},
        {"www.ck", "ck", "www.ck"},
        {"a.www.ck", "ck", "www.ck"},
        {"a.b.kawasaki.jp", "b.kawasaki.jp", "a.b.kawasaki.jp"},
        {"city.kawasaki.jp", "kawasaki.jp", "city.kawasaki.jp"},
        // A rule of the list's private section, and an internationalized rule as its A-labels hold it.
        {"foo.github.io", "github.io", "foo.github.io"},
        {"xn--85x722f.xn--55qx5d.cn", "xn--55qx5d.cn", "xn--85x722f.xn--55qx5d.cn"},
        // A trailing dot stays with the suffix.
        {"example.com.", "com.", "example.com."},
        // An IP address is no domain.
        {"127.0.0.1", nullptr, nullptr},
        {"[::1]", nullptr, nullptr},
    };
    for (const Case& c : cases) {
        INFO(c.host);
        PrStringView suffix = prUrlHostPublicSuffix(c.host);
        PrStringView registrable = prUrlHostRegistrableDomain(c.host);
        CHECK((suffix.data == nullptr) == (c.suffix == nullptr));
        CHECK(text(suffix) == (c.suffix != nullptr ? c.suffix : ""));
        CHECK((registrable.data == nullptr) == (c.registrable == nullptr));
        CHECK(text(registrable) == (c.registrable != nullptr ? c.registrable : ""));
    }
}

TEST_CASE("hosts are schemelessly same site if they share a registrable domain, or are one host without one") {
    CHECK(prUrlHostsAreSchemelesslySameSite("a.example.com", "b.example.com"));
    CHECK(prUrlHostsAreSchemelesslySameSite("example.com", "www.example.com"));
    CHECK_FALSE(prUrlHostsAreSchemelesslySameSite("a.github.io", "b.github.io"));
    CHECK_FALSE(prUrlHostsAreSchemelesslySameSite("example.com", "example.org"));
    CHECK(prUrlHostsAreSchemelesslySameSite("127.0.0.1", "127.0.0.1"));
    CHECK_FALSE(prUrlHostsAreSchemelesslySameSite("127.0.0.1", "127.0.0.2"));
    CHECK_FALSE(prUrlHostsAreSchemelesslySameSite("localhost.example", "127.0.0.1"));
}

TEST_CASE("a host parses as a special URL's host does") {
    PrRawString parsed{};
    REQUIRE(prUrlHostParse("EXAMPLE.Com", &parsed) == PrStatus_Ok);
    CHECK(take(parsed) == "example.com");
    PrRawString failed{};
    CHECK(prUrlHostParse("exa mple.com", &failed) == PrStatus_Syntax);
    CHECK(prRawStringIsNull(&failed));
}

TEST_CASE("a lone surrogate in text that the URL API takes is U+FFFD, as in a USVString") {
    PrUrl* url = parse("https://example.org/a\xED\xA0\x80?q=\xED\xA0\x80");
    CHECK(text(prUrlPath(url)) == "/a%EF%BF%BD");
    CHECK(text(prUrlQuery(url)) == "q=%EF%BF%BD");
    PrUrlSearchParams* params = prUrlSearchParams(url);
    CHECK(text(prUrlSearchParamsGet(params, "q")) == "\xEF\xBF\xBD");
    prUrlSearchParamsAppend(params, "\xED\xB0\x80", "x");
    CHECK(prUrlSearchParamsHas(params, "\xEF\xBF\xBD", PrStringView{}));
    prUrlDestroy(url);
}

TEST_CASE("a URL is potentially trustworthy by its scheme, its host, or the URL that a blob: URL holds") {
    struct Case {
        const char* url;
        bool trustworthy;
    };
    const Case kCases[] = {
        {"https://example.org/", true},   {"wss://example.org/", true},
        {"http://example.org/", false},   {"ws://example.org/", false},
        {"http://localhost:8000/", true}, {"http://a.localhost/", true},
        {"http://127.0.0.1:8000/", true}, {"http://127.1.2.3/", true},
        {"http://[::1]:80/", true},       {"http://[::2]/", false},
        {"file:///tmp/a.html", true},     {"data:text/html,x", true},
        {"about:blank", true},            {"about:srcdoc", true},
        {"about:other", false},           {"blob:https://example.org/id", true},
        {"blob:http://example.org/id", false},
        // Only an IPv4 address is in 127.0.0.0/8, and an opaque origin is never trustworthy.
        {"http://127.example/", false},   {"http://127.0.0.1./", true},
        {"http://localhost./", true},     {"foo://127.0.0.1/", false},
        {"blob:http://localhost/id", true},
    };
    for (const Case& c : kCases) {
        CAPTURE(c.url);
        PrUrl* url = parse(c.url);
        CHECK(prUrlIsPotentiallyTrustworthy(url) == c.trustworthy);
        prUrlDestroy(url);
    }
}
