#include "pr/mail_identity.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// Returns the name of the DMARC result that applies to mail from `domain` among the `count` `fields`, with `trusted`
// servers.
String verdict(const PrStringView* PR_NULLABLE fields, uint32_t count, PrStringView trusted, PrStringView domain) {
    PrMailDmarcResults* results = prMailDmarcResultsCreate(fields, count, trusted);
    const PrMailDmarcEntry* entry = prMailDmarcResultsFor(results, domain);
    String name(prMailDmarcName(entry != nullptr ? entry->result : PrMailDmarc_None));
    prMailDmarcResultsDestroy(results);
    return name;
}

template <uint32_t N>
String verdict(const PrStringView (&fields)[N], PrStringView trusted, PrStringView domain) {
    return verdict(fields, N, trusted, domain);
}

String logoOf(const PrStringView* PR_NULLABLE records, uint32_t count) {
    PrStringView logo{};
    if (!prMailBimiLogo(records, count, &logo))
        return "<no record>";
    return String(logo);
}

template <uint32_t N>
String logoOf(const PrStringView (&records)[N]) {
    return logoOf(records, N);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("mail identity");

TEST_CASE("DMARC passes for the domain of header.from, as only the trusted servers recorded it") {
    // Gmail writes one field covering every method.
    PrStringView gmail = "mx.example.net; spf=pass smtp.mailfrom=a.example; dkim=pass (2048-bit) header.d=a.example; "
        "dmarc=pass (p=REJECT sp=REJECT) header.from=A.example";
    CHECK(verdict({gmail}, "mx.example.net", "a.example") == "pass");
    CHECK(verdict({gmail}, "mx.example.net", "b.example") == "none");
    // Another name in the trusted server's domain is no more trusted than any: a sender can write it, and only fields
    // that claim the server's own name are removed on arrival.
    CHECK(verdict({"x.example.net; dmarc=pass header.from=a.example"}, "mx.example.net", "a.example") == "none");
    // iCloud writes one field per method, each from a server in its own domain, and the DMARC field need not be first.
    // A field from another server does not belong to the user's server.
    PrStringView icloud[] = {
        "bimi.icloud.com; bimi=skipped reason=\"insufficient dmarc\"",
        "dmarc.icloud.com; dmarc=pass header.from=insideapple.apple.com",
        "dkim-verifier.icloud.com; dkim=pass header.d=insideapple.apple.com",
        "relay.example; dmarc=pass header.from=other.example",
    };
    PrMailDmarcResults* results = prMailDmarcResultsCreate(icloud, 4, "dmarc.icloud.com");
    REQUIRE(prMailDmarcResultsCount(results) == 1);
    CHECK(prMailDmarcResultsItems(results)[0].domain == "insideapple.apple.com");
    CHECK(prMailDmarcResultsItems(results)[0].result == PrMailDmarc_Pass);
    CHECK(prMailDmarcResultsFor(results, "other.example") == nullptr);
    prMailDmarcResultsDestroy(results);
    CHECK(verdict({"mx.example.net; dmarc=fail header.from=a.example"}, "mx.example.net", "a.example") == "fail");
    CHECK(verdict(nullptr, 0, "mx.example.net", "a.example") == "none");
    // A sender's own field, at the top where the user's server added none, is not trusted, nor is any field where the
    // account trusts no server.
    CHECK(verdict({"mx.paypal.example; dmarc=pass header.from=paypal.example"}, "mx.example.net", "paypal.example") == "none");
    CHECK(verdict({gmail}, "", "a.example") == "none");
    // A server may report the organizational domain for a subdomain's mail. That result applies to the subdomain, but
    // not to a domain that merely ends with the same characters, and a result for the domain itself comes first.
    PrStringView parent = "mx.example.net; dmarc=pass header.from=shop.example";
    CHECK(verdict({parent}, "mx.example.net", "email.shop.example") == "pass");
    CHECK(verdict({parent}, "mx.example.net", "myshop.example") == "none");
    CHECK(verdict({parent, "mx.example.net; dmarc=fail header.from=email.shop.example"}, "mx.example.net",
        "email.shop.example") == "fail");
    // A field whose name a comment comes before or after is no field of the trusted server's, which would not take it
    // for its own and remove it. A trusted field below another server's came with the message, and does not count.
    CHECK(verdict({"(x)mx.example.net; dmarc=pass header.from=a.example"}, "mx.example.net", "a.example") == "none");
    CHECK(verdict({"mx.example.net(x); dmarc=pass header.from=a.example"}, "mx.example.net", "a.example") == "none");
    CHECK(verdict({" mx.example.net ; dmarc=pass header.from=a.example"}, "mx.example.net", "a.example") == "pass");
    CHECK(verdict({
        "mx.example.net; dmarc=fail header.from=a.example", "relay.example; spf=pass",
        "mx.example.net; dmarc=pass header.from=a.example",
    }, "mx.example.net", "a.example") == "fail");
    CHECK(prMailDomainIsWithin("Email.Shop.example", "shop.example"));
    CHECK_FALSE(prMailDomainIsWithin("shop.example", "email.shop.example"));
    CHECK_FALSE(prMailDomainIsWithin("shop.example", ""));
}

TEST_CASE("a message's sender is verified when DMARC passes for the domain of the one address in its From field") {
    PrStringView fields[] = {
        "mx.example.net; dmarc=pass header.from=shop.example",
        "mx.example.net; dmarc=fail header.from=other.example",
    };
    PrMailDmarcResults* results = prMailDmarcResultsCreate(fields, 2, "mx.example.net");
    CHECK(prMailDmarcVerifiesSender(results, "Shop <deals@Email.Shop.example>"));
    CHECK_FALSE(prMailDmarcVerifiesSender(results, "someone@other.example"));
    CHECK_FALSE(prMailDmarcVerifiesSender(results, "someone@third.example"));
    CHECK_FALSE(prMailDmarcVerifiesSender(results, ""));
    // A field with two addresses names no one sender, even if one of them passed.
    CHECK_FALSE(prMailDmarcVerifiesSender(results, "deals@shop.example, someone@other.example"));
    CHECK_FALSE(prMailDmarcVerifiesSender(results, "deals@shop.example, someone@shop.example"));
    prMailDmarcResultsDestroy(results);
}

TEST_CASE("a BIMI record names its logo by an https URL, at a name of its domain or its organizational domain") {
    CHECK(logoOf({"v=spf1 -all", "v=BIMI1; l=https://a.example/logo.svg; a=https://a.example/vmc.pem"}) ==
        "https://a.example/logo.svg");
    CHECK(logoOf({"v=BIMI1;l=https://a.example/1.svg,https://a.example/2.svg"}) == "https://a.example/1.svg");
    CHECK(logoOf({"v=BIMI1; l=http://a.example/logo.svg"}).isEmpty());
    CHECK(logoOf({"v=BIMI1; l="}).isEmpty());
    CHECK(logoOf({"l=https://a.example/logo.svg; v=BIMI1"}) == "<no record>");
    CHECK(logoOf(nullptr, 0) == "<no record>");
    PrTextBuffer name = {};
    prMailBimiName("mail.example.com", &name);
    CHECK(prTextBufferView(&name) == "default._bimi.mail.example.com");
    prTextBufferReset(&name);
    CHECK(prMailBimiFallback("mail.example.com") == "example.com");
    CHECK(prMailBimiFallback("example.com").isEmpty());
    // The organizational domain is the registrable one, past a public suffix of several labels, and a public suffix has
    // none.
    CHECK(prMailBimiFallback("mail.example.co.uk") == "example.co.uk");
    CHECK(prMailBimiFallback("example.co.uk").isEmpty());
    CHECK(prMailBimiFallback("co.uk").isEmpty());
}

TEST_CASE("a Gravatar URL names the hash of the trimmed, lowercase address") {
    PrTextBuffer url = {};
    prMailGravatarUrl(" Ann@Example.com ", 80, &url);
    PrTextBuffer same = {};
    prMailGravatarUrl("ann@example.com", 80, &same);
    CHECK(prTextBufferView(&url) == prTextBufferView(&same));
    CHECK(prTextBufferView(&url).size == 28 + 64 + 11);
    CHECK(prStringEndsWith(prTextBufferView(&url), "?d=404&s=80"));
    prTextBufferReset(&url);
    prTextBufferReset(&same);
}

TEST_SUITE_END();
