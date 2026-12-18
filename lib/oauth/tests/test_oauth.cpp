#include "pr/alloc.h"
#include "pr/array.h"
#include "pr/function.h"
#include "pr/http_backend.h"
#include "pr/net.h"
#include "pr/net_null.h"
#include "pr/oauth.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestOauthCApi(void);

namespace pr_impl {

namespace {

using namespace pr;

// An event's contents.
struct Seen {
    PrOauthEventKind kind;
    String userCode;
    String verificationUri;
    String accessToken;
    String refreshToken;
    bool refreshGiven;
    uint32_t expiresIn;
    String error;
    String description;
};

// A provider's answer to a request: a status and a JSON body, or a failure to reach it.
struct Answer {
    uint16_t status;
    String body;
    bool unreachable;
};

// An exchange of the fake HTTP source, which answers once the loop runs, as a network answers after the call that asks.
struct FakeExchange {
    PrHttpExchange base;
    struct Fixture* fixture;
    PrHttpExchangeFn event;
    void* PR_NULLABLE context;
    Answer answer;
    size_t read;
    bool destroyed;
};

// The provider's requests and their answers, over the null network, whose clock the test moves: no poll waits for real
// time to pass.
struct Fixture {
    PrNet* net = prNetNullCreate(manualClock());
    PrHttp http{};
    PrOauthExchange* exchange = nullptr;
    Array<Seen> seen;
    Array<String> requests;                                         // each request's URL path and form, as "path?form"
    Function<Answer(PrStringView path, PrStringView form)> answers; // the provider's answer to each request
    Array<FakeExchange*> exchanges;

    Fixture() {
        http.net = net;
        http.destroyFn = [](PrHttp*) {};
        http.exchangeCreateFn = [](PrHttp* base, const PrHttpRequestDesc* desc, PrHttpExchange** out) -> PrStatus {
            Fixture* f = reinterpret_cast<Fixture*>(reinterpret_cast<char*>(base) - offsetof(Fixture, http));
            PrStringView url = desc->url;
            PrStringView path = prStringFrom(url, prStringFind(url, "/oauth/"));
            String form(prStringFromBytes(desc->body));
            f->requests.push(format("{}?{}", path, form.view()));
            FakeExchange* exchange = allocZeroed<FakeExchange>();
            *exchange = FakeExchange{
                .base = {
                    .destroyFn = [](PrHttpExchange* e) { reinterpret_cast<FakeExchange*>(e)->destroyed = true; },
                    .statusFn = [](const PrHttpExchange* e) {
                        return reinterpret_cast<const FakeExchange*>(e)->answer.status;
                    },
                    .headerCountFn = [](const PrHttpExchange*) -> uint32_t { return 0; },
                    .headerFn = [](const PrHttpExchange*, uint32_t) { return PrHttpHeader{}; },
                    .readFn = [](PrHttpExchange* e, uint8_t* output, size_t capacity) -> size_t {
                        FakeExchange* fake = reinterpret_cast<FakeExchange*>(e);
                        PrStringView rest = prStringFrom(fake->answer.body.view(), fake->read);
                        size_t count = rest.size < capacity ? rest.size : capacity;
                        prMemCopy(output, rest.data, count);
                        fake->read += count;
                        return count;
                    },
                    .errorFn = [](const PrHttpExchange* e) -> PrNetError {
                        if (reinterpret_cast<const FakeExchange*>(e)->answer.unreachable)
                            return PrNetError_Refused;
                        return PrNetError_None;
                    },
                    .protocolFn = [](const PrHttpExchange*) -> PrStringView { return "HTTP/1.1"; },
                },
                .fixture = f,
                .event = desc->event,
                .context = desc->context,
                .answer = f->answers(path, form),
            };
            f->exchanges.push(exchange);
            prNetPost(f->net, answer, exchange);
            *out = &exchange->base;
            return PrStatus_Ok;
        };
    }

    ~Fixture() {
        prOauthExchangeDestroy(exchange);
        prNetNullRun(net);
        for (FakeExchange* fake : exchanges)
            prMemoryFree(fake);
        prNetDestroy(net);
    }

    // Delivers an exchange's answer, unless its owner destroyed it first.
    static void answer(void* PR_NULLABLE context) {
        FakeExchange* fake = static_cast<FakeExchange*>(context);
        if (fake->destroyed)
            return;
        PrHttpExchange* base = &fake->base;
        if (fake->answer.unreachable) {
            fake->event(fake->context, base, PrHttpEvent_Fail);
            return;
        }
        fake->event(fake->context, base, PrHttpEvent_Response);
        if (!fake->destroyed)
            fake->event(fake->context, base, PrHttpEvent_End);
    }

    PrOauthProvider provider(PrStringView clientId = "courier", PrStringView scope = "mail offline_access") const {
        return PrOauthProvider{
            .deviceEndpoint = "https://provider.example/oauth/devicecode",
            .tokenEndpoint = "https://provider.example/oauth/token",
            .clientId = clientId,
            .scope = scope,
        };
    }

    static void onEvent(void* PR_NULLABLE context, const PrOauthEvent* event) {
        Fixture* fixture = static_cast<Fixture*>(context);
        fixture->seen.push(Seen{
            .kind = event->kind,
            .userCode = event->userCode,
            .verificationUri = event->verificationUri,
            .accessToken = event->accessToken,
            .refreshToken = event->refreshToken,
            .refreshGiven = event->refreshToken.data != nullptr,
            .expiresIn = event->expiresIn,
            .error = event->error,
            .description = event->description,
        });
    }

    // Returns how many requests went to `path`.
    uint32_t requestsTo(PrStringView path) const {
        uint32_t count = 0;
        for (const String& request : requests)
            count += prStringStartsWith(request.view(), path) ? 1 : 0;
        return count;
    }
};

// A device code answer with an interval of one second.
Answer deviceCode(PrStringView code) {
    return Answer{
        .status = 200,
        .body = format("{{\"device_code\":\"{}\",\"user_code\":\"ABCD-EFGH\","
            "\"verification_uri\":\"https://example.test/device\",\"expires_in\":900,\"interval\":1}}", code),
    };
}

const Answer kPending{.status = 400, .body = "{\"error\":\"authorization_pending\"}"};
const Answer kTokens{
    .status = 200,
    .body = "{\"access_token\":\"access-1\",\"refresh_token\":\"refresh-1\","
        "\"token_type\":\"Bearer\",\"expires_in\":3600}",
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("oauth");

TEST_CASE("oauth: the public headers compile as C") {
    CHECK(prTestOauthCApi() == 0);
}

TEST_CASE("oauth: a device sign-in reports its code, polls at the provider's interval, slows down when asked, and reports the tokens") {
    Fixture f;
    uint32_t polls = 0;
    f.answers = [&](PrStringView path, PrStringView form) {
        if (path == "/oauth/devicecode") {
            CHECK(prStringContains(form, "client_id=courier"));
            return deviceCode("allow");
        }
        CHECK(prStringContains(form, "device_code=allow"));
        ++polls;
        if (polls == 1)
            return kPending;
        if (polls == 2)
            return Answer{.status = 400, .body = "{\"error\":\"slow_down\"}"};
        return kTokens;
    };
    PrOauthProvider provider = f.provider();
    REQUIRE(prOauthExchangeBeginSignIn(&f.http, &provider, Fixture::onEvent, &f, &f.exchange) == PrStatus_Ok);
    prNetNullRun(f.net);
    REQUIRE(f.seen.count() == 1);
    CHECK(f.seen[0].kind == PrOauthEventKind_Code);
    CHECK(f.seen[0].userCode == "ABCD-EFGH");
    CHECK(f.seen[0].verificationUri == "https://example.test/device");
    // The first poll waits for the interval of one second.
    prNetNullAdvance(f.net, 900);
    CHECK(polls == 0);
    prNetNullAdvance(f.net, 100);
    CHECK(polls == 1);
    prNetNullAdvance(f.net, 1000);
    CHECK(polls == 2);
    // Slowing down adds five seconds to the interval.
    prNetNullAdvance(f.net, 5900);
    CHECK(polls == 2);
    prNetNullAdvance(f.net, 100);
    CHECK(polls == 3);
    REQUIRE(f.seen.count() == 2);
    CHECK(f.seen[1].kind == PrOauthEventKind_Tokens);
    CHECK(f.seen[1].accessToken == "access-1");
    CHECK(f.seen[1].refreshToken == "refresh-1");
    CHECK(f.seen[1].expiresIn == 3600);
}

TEST_CASE("oauth: a sign-in whose verification page is not an https address fails, without reporting a code") {
    Fixture f;
    PrStringView pages[] = {"javascript:alert(1)", "file:///Applications/Calculator.app", "http://example.test/device"};
    for (PrStringView page : pages) {
        f.answers = [&](PrStringView, PrStringView) {
            return Answer{
                .status = 200,
                .body = format("{{\"device_code\":\"d\",\"user_code\":\"ABCD-EFGH\",\"verification_uri\":\"{}\","
                    "\"expires_in\":900,\"interval\":1}}", page),
            };
        };
        f.seen.clear();
        PrOauthProvider provider = f.provider();
        REQUIRE(prOauthExchangeBeginSignIn(&f.http, &provider, Fixture::onEvent, &f, &f.exchange) == PrStatus_Ok);
        prNetNullRun(f.net);
        REQUIRE(f.seen.count() == 1);
        CHECK(f.seen[0].kind == PrOauthEventKind_Failed);
        CHECK(f.requestsTo("/oauth/token") == 0);
        prOauthExchangeDestroy(f.exchange);
        f.exchange = nullptr;
    }
}

TEST_CASE("oauth: a poll that cannot reach the provider, or that the provider fails, is made again, more slowly") {
    Fixture f;
    uint32_t polls = 0;
    f.answers = [&](PrStringView path, PrStringView) {
        if (path == "/oauth/devicecode")
            return deviceCode("allow");
        ++polls;
        if (polls == 1)
            return Answer{.unreachable = true};
        if (polls == 2)
            return Answer{.status = 503, .body = "<html>busy</html>"};
        return kTokens;
    };
    PrOauthProvider provider = f.provider();
    REQUIRE(prOauthExchangeBeginSignIn(&f.http, &provider, Fixture::onEvent, &f, &f.exchange) == PrStatus_Ok);
    prNetNullRun(f.net);
    prNetNullAdvance(f.net, 1000);
    CHECK(polls == 1);
    // Each failure doubles the interval: two seconds, then four.
    prNetNullAdvance(f.net, 1900);
    CHECK(polls == 1);
    prNetNullAdvance(f.net, 100);
    CHECK(polls == 2);
    prNetNullAdvance(f.net, 3900);
    CHECK(polls == 2);
    prNetNullAdvance(f.net, 100);
    CHECK(polls == 3);
    REQUIRE(f.seen.count() == 2);
    CHECK(f.seen[1].kind == PrOauthEventKind_Tokens);
}

TEST_CASE("oauth: a sign-in whose token endpoint no request can be made to does not start") {
    Fixture f;
    f.answers = [&](PrStringView, PrStringView) { return deviceCode("allow"); };
    PrOauthProvider provider = f.provider();
    provider.tokenEndpoint = "ftp://provider.example/oauth/token";
    CHECK(prOauthExchangeBeginSignIn(&f.http, &provider, Fixture::onEvent, &f, &f.exchange) == PrStatus_NotSupported);
    CHECK(f.exchange == nullptr);
    provider.tokenEndpoint = "not a url";
    CHECK(prOauthExchangeBeginSignIn(&f.http, &provider, Fixture::onEvent, &f, &f.exchange) == PrStatus_InvalidData);
    CHECK(f.requests.isEmpty());
}

TEST_CASE("oauth: no exchange sends its secrets to an endpoint without TLS") {
    Fixture f;
    f.answers = [&](PrStringView, PrStringView) { return deviceCode("allow"); };
    PrOauthProvider provider = f.provider();
    provider.tokenEndpoint = "http://provider.example/oauth/token";
    CHECK(prOauthExchangeBeginSignIn(&f.http, &provider, Fixture::onEvent, &f, &f.exchange) == PrStatus_NotAllowed);
    CHECK(prOauthExchangeBeginRefresh(&f.http, &provider, "refresh", Fixture::onEvent, &f, &f.exchange) ==
        PrStatus_NotAllowed);
    provider = f.provider();
    provider.deviceEndpoint = "http://provider.example/oauth/devicecode";
    CHECK(prOauthExchangeBeginSignIn(&f.http, &provider, Fixture::onEvent, &f, &f.exchange) == PrStatus_NotAllowed);
    CHECK(f.exchange == nullptr);
    CHECK(f.requests.isEmpty());
}

TEST_CASE("oauth: backing off after a failed poll never polls faster than the provider asked") {
    Fixture f;
    uint32_t polls = 0;
    f.answers = [&](PrStringView path, PrStringView) {
        if (path == "/oauth/devicecode") {
            return Answer{
                .status = 200,
                .body = "{\"device_code\":\"allow\",\"user_code\":\"ABCD-EFGH\","
                    "\"verification_uri\":\"https://example.test/device\",\"expires_in\":900,\"interval\":90}",
            };
        }
        ++polls;
        return polls == 1 ? Answer{.unreachable = true} : kTokens;
    };
    PrOauthProvider provider = f.provider();
    REQUIRE(prOauthExchangeBeginSignIn(&f.http, &provider, Fixture::onEvent, &f, &f.exchange) == PrStatus_Ok);
    prNetNullRun(f.net);
    prNetNullAdvance(f.net, 90000);
    CHECK(polls == 1);
    // The interval of 90 seconds is past the minute that backing off grows to, so it stays.
    prNetNullAdvance(f.net, 89000);
    CHECK(polls == 1);
    prNetNullAdvance(f.net, 1000);
    CHECK(polls == 2);
}

TEST_CASE("oauth: a sign-in that the user declines, or of a client that the provider does not know, fails") {
    Fixture f;
    f.answers = [&](PrStringView path, PrStringView form) {
        if (!prStringContains(form, "client_id=courier"))
            return Answer{.status = 400, .body = "{\"error\":\"invalid_client\",\"error_description\":\"unknown\"}"};
        if (path == "/oauth/devicecode")
            return deviceCode("deny");
        return Answer{
            .status = 400,
            .body = "{\"error\":\"authorization_declined\",\"error_description\":\"the user said no\"}",
        };
    };
    PrOauthProvider declined = f.provider();
    REQUIRE(prOauthExchangeBeginSignIn(&f.http, &declined, Fixture::onEvent, &f, &f.exchange) == PrStatus_Ok);
    prNetNullRun(f.net);
    prNetNullAdvance(f.net, 1000);
    REQUIRE(f.seen.count() == 2);
    CHECK(f.seen[1].kind == PrOauthEventKind_Failed);
    CHECK(f.seen[1].error == "authorization_declined");
    CHECK(f.seen[1].description == "the user said no");

    PrOauthProvider unknown = f.provider("stranger");
    prOauthExchangeDestroy(f.exchange);
    REQUIRE(prOauthExchangeBeginSignIn(&f.http, &unknown, Fixture::onEvent, &f, &f.exchange) == PrStatus_Ok);
    prNetNullRun(f.net);
    REQUIRE(f.seen.count() == 3);
    CHECK(f.seen[2].kind == PrOauthEventKind_Failed);
    CHECK(f.seen[2].error == "invalid_client");
}

TEST_CASE("oauth: a refresh trades the refresh token for an access token, and fails for one the provider refuses") {
    Fixture f;
    f.answers = [&](PrStringView, PrStringView form) {
        if (prStringContains(form, "refresh_token=refresh-1"))
            return Answer{.status = 200, .body = "{\"access_token\":\"access-2\",\"expires_in\":3600}"};
        if (prStringContains(form, "refresh_token=refresh-huge")) {
            String huge("{\"access_token\":\"");
            for (uint32_t i = 0; i < (2u << 20); ++i)
                huge.append('a');
            huge.append("\"}");
            return Answer{.status = 200, .body = huge};
        }
        return Answer{.status = 400, .body = "{\"error\":\"invalid_grant\",\"error_description\":\"the token is no good\"}"};
    };
    PrOauthProvider provider = f.provider();
    REQUIRE(prOauthExchangeBeginRefresh(&f.http, &provider, "refresh-1", Fixture::onEvent, &f, &f.exchange) ==
        PrStatus_Ok);
    prNetNullRun(f.net);
    REQUIRE(f.seen.count() == 1);
    CHECK(f.seen[0].kind == PrOauthEventKind_Tokens);
    CHECK(f.seen[0].accessToken == "access-2");
    // The provider returned no new refresh token, so the caller's existing one remains valid.
    CHECK(!f.seen[0].refreshGiven);

    prOauthExchangeDestroy(f.exchange);
    REQUIRE(prOauthExchangeBeginRefresh(&f.http, &provider, "refresh-old", Fixture::onEvent, &f, &f.exchange) ==
        PrStatus_Ok);
    prNetNullRun(f.net);
    REQUIRE(f.seen.count() == 2);
    CHECK(f.seen[1].kind == PrOauthEventKind_Failed);
    CHECK(f.seen[1].error == "invalid_grant");
    CHECK(f.seen[1].description == "the token is no good");

    // An answer larger than any provider gives fails the exchange.
    prOauthExchangeDestroy(f.exchange);
    REQUIRE(prOauthExchangeBeginRefresh(&f.http, &provider, "refresh-huge", Fixture::onEvent, &f, &f.exchange) ==
        PrStatus_Ok);
    prNetNullRun(f.net);
    REQUIRE(f.seen.count() == 3);
    CHECK(f.seen[2].kind == PrOauthEventKind_Failed);
    CHECK(f.seen[2].description == "the provider's answer is too large");
}

TEST_SUITE_END();
