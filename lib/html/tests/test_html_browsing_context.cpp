// Opener policies: the Cross-Origin-Opener-Policy header, and when a navigation needs a browsing context group switch.

#include "pr/url.h"

#include "html/src/html_browsing_context.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// Returns the opener policy that `header` gives a top-level document at `url`, whose environment is secure if the URL
// is potentially trustworthy.
HtmlOpenerPolicy policyOf(PrStringView header, PrStringView url) {
    PrUrl* parsed = nullptr;
    REQUIRE(prUrlCreate(url, nullptr, PrCharset_Utf8, &parsed) == PrStatus_Ok);
    HtmlOpenerPolicy policy =
        htmlOpenerPolicyParse(header, PrFetchEmbedderPolicy_UnsafeNone, prUrlIsPotentiallyTrustworthy(parsed));
    prUrlDestroy(parsed);
    return policy;
}

// Returns the embedder policy of a document at `url` whose response's header is `header`, whose initiator has
// RequireCorp and whose parent has Credentialless.
PrFetchEmbedderPolicy embedderPolicyOf(PrStringView url, PrStringView header, bool secure) {
    PrUrl* parsed = nullptr;
    REQUIRE(prUrlCreate(url, nullptr, PrCharset_Utf8, &parsed) == PrStatus_Ok);
    PrFetchEmbedderPolicy policy = htmlDocumentEmbedderPolicy(parsed, header, PrFetchEmbedderPolicy_RequireCorp,
        PrFetchEmbedderPolicy_Credentialless, secure);
    prUrlDestroy(parsed);
    return policy;
}

constexpr PrStringView kA = "https://a.test";
constexpr PrStringView kB = "https://b.test";

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an opener policy is the header's token, over a potentially trustworthy URL") {
    CHECK(policyOf("same-origin", "https://a.test/") == HtmlOpenerPolicy_SameOrigin);
    CHECK(policyOf("same-origin-allow-popups", "https://a.test/") == HtmlOpenerPolicy_SameOriginAllowPopups);
    CHECK(policyOf("noopener-allow-popups", "https://a.test/") == HtmlOpenerPolicy_NoopenerAllowPopups);
    CHECK(policyOf("  same-origin;  report-to=\"endpoint\"", "https://a.test/") == HtmlOpenerPolicy_SameOrigin);
    CHECK(policyOf("unsafe-none", "https://a.test/") == HtmlOpenerPolicy_UnsafeNone);
    CHECK(policyOf("same-origin", "http://localhost/") == HtmlOpenerPolicy_SameOrigin);
    // A header that does not parse as one token, or names no policy, is ignored, and so is any over plain HTTP.
    CHECK(policyOf("\"same-origin\"", "https://a.test/") == HtmlOpenerPolicy_UnsafeNone);
    CHECK(policyOf("same-origin, same-origin", "https://a.test/") == HtmlOpenerPolicy_UnsafeNone);
    CHECK(policyOf("Same-Origin", "https://a.test/") == HtmlOpenerPolicy_UnsafeNone);
    CHECK(policyOf("same-origin ;report-to=\"endpoint\"", "https://a.test/") == HtmlOpenerPolicy_UnsafeNone);
    CHECK(policyOf("same-origin", "http://a.test/") == HtmlOpenerPolicy_UnsafeNone);
    CHECK(policyOf(PrStringView{}, "https://a.test/") == HtmlOpenerPolicy_UnsafeNone);
}

TEST_CASE("an embedder policy is the header's in a secure context, and a local scheme's is inherited") {
    CHECK(embedderPolicyOf("https://a.test/", "require-corp", true) == PrFetchEmbedderPolicy_RequireCorp);
    CHECK(embedderPolicyOf("https://a.test/", "credentialless", true) == PrFetchEmbedderPolicy_Credentialless);
    CHECK(embedderPolicyOf("https://a.test/", "require-corp", false) == PrFetchEmbedderPolicy_UnsafeNone);
    CHECK(embedderPolicyOf("https://a.test/", PrStringView{}, true) == PrFetchEmbedderPolicy_UnsafeNone);
    // about:srcdoc takes its container's policy, and any other local scheme its initiator's, whatever the header.
    CHECK(embedderPolicyOf("about:srcdoc", "unsafe-none", true) == PrFetchEmbedderPolicy_Credentialless);
    CHECK(embedderPolicyOf("about:blank", PrStringView{}, false) == PrFetchEmbedderPolicy_RequireCorp);
    CHECK(embedderPolicyOf("data:text/html,x", PrStringView{}, true) == PrFetchEmbedderPolicy_RequireCorp);
    CHECK(embedderPolicyOf("blob:https://a.test/1", PrStringView{}, true) == PrFetchEmbedderPolicy_RequireCorp);
}

TEST_CASE("a navigation between documents of matching opener policies keeps its browsing context group") {
    // html/#matching-coop: unsafe-none on both sides matches; otherwise the policies and the origins must be the same.
    CHECK(!htmlOpenerPolicySwitches(false, kA, HtmlOpenerPolicy_UnsafeNone, kB, HtmlOpenerPolicy_UnsafeNone));
    CHECK(!htmlOpenerPolicySwitches(false, kA, HtmlOpenerPolicy_SameOrigin, kA, HtmlOpenerPolicy_SameOrigin));
    CHECK(htmlOpenerPolicySwitches(false, kA, HtmlOpenerPolicy_SameOrigin, kB, HtmlOpenerPolicy_SameOrigin));
    CHECK(htmlOpenerPolicySwitches(false, kA, HtmlOpenerPolicy_UnsafeNone, kA, HtmlOpenerPolicy_SameOrigin));
    CHECK(htmlOpenerPolicySwitches(false, kA, HtmlOpenerPolicy_SameOriginAllowPopups, kA, HtmlOpenerPolicy_UnsafeNone));
    // Two opaque origins are never the same.
    CHECK(htmlOpenerPolicySwitches(false, "null", HtmlOpenerPolicy_SameOrigin, "null", HtmlOpenerPolicy_SameOrigin));
}

TEST_CASE("a popup's first navigation keeps its group under an opener that allows popups, and noopener never does") {
    // html/#check-browsing-context-group-switch-coop-value-popup
    CHECK(!htmlOpenerPolicySwitches(true, kA, HtmlOpenerPolicy_SameOriginAllowPopups, kB, HtmlOpenerPolicy_UnsafeNone));
    CHECK(!htmlOpenerPolicySwitches(true, kA, HtmlOpenerPolicy_NoopenerAllowPopups, kB, HtmlOpenerPolicy_UnsafeNone));
    CHECK(htmlOpenerPolicySwitches(true, kA, HtmlOpenerPolicy_SameOrigin, kB, HtmlOpenerPolicy_UnsafeNone));
    CHECK(htmlOpenerPolicySwitches(true, kA, HtmlOpenerPolicy_NoopenerAllowPopups, kA,
        HtmlOpenerPolicy_NoopenerAllowPopups));
    CHECK(!htmlOpenerPolicySwitches(true, kA, HtmlOpenerPolicy_SameOrigin, kA, HtmlOpenerPolicy_SameOrigin));
}
