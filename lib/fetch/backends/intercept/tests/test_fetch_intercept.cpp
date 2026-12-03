#include "pr/array.h"
#include "pr/fetch_intercept.h"
#include "pr/net_null.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/time.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace pr;

namespace {

// A host that answers every request with the URL that it asked for, or fails a request for /fail, holds a request for
// /later until the test answers it, passes a request for /next on, and answers a request for /moved as if a redirect
// had moved it to /moved/here.
struct Host {
    Array<String> asked;
    PrFetchInterceptRequest* PR_NULLABLE held;
};

void answer(void* PR_NULLABLE context, PrFetchInterceptRequest* request) {
    Host* host = static_cast<Host*>(context);
    PrStringView url = request->desc.url;
    String location(url);
    host->asked.push(location);
    if (prStringEndsWith(location, "/fail")) {
        prFetchInterceptRequestFail(request, PrNetError_Refused);
    } else if (prStringEndsWith(location, "/later")) {
        host->held = request;
    } else if (prStringEndsWith(location, "/next")) {
        prFetchInterceptRequestPass(request);
    } else if (prStringEndsWith(location, "/moved")) {
        String moved = format("{}/here", location);
        PrFetchInterceptResponse response{.status = 200, .url = moved};
        prFetchInterceptRequestRespond(request, &response);
    } else {
        PrFetchHeader header{"Content-Type", "text/plain"};
        PrFetchInterceptResponse response{
            .status = 200,
            .headers = &header,
            .headerCount = 1,
            .body = prStringBytes(location),
        };
        prFetchInterceptRequestRespond(request, &response);
    }
}

// The next fetcher's host, which answers with a 404 and an opaque response.
void answerNext(void*, PrFetchInterceptRequest* request) {
    PrFetchInterceptResponse response{.status = 404, .type = PrFetchResponseType_Opaque};
    prFetchInterceptRequestRespond(request, &response);
}

// What one fetch received.
struct Probe {
    Array<PrFetchEvent> events;
    uint16_t status;
    PrFetchResponseType type;
    String contentType;
    String url;
    String body;
    PrNetError error;
    PrFetchTiming timing;
    PrFetch* PR_NULLABLE fetch;
};

void probeEvent(void* PR_NULLABLE context, PrFetch* fetch, PrFetchEvent event) {
    Probe* probe = static_cast<Probe*>(context);
    probe->events.push(event);
    if (event == PrFetchEvent_Response) {
        probe->status = prFetchStatus(fetch);
        probe->type = prFetchResponseType(fetch);
        probe->contentType = String::adopt(prFetchHeaderCombined(fetch, "content-type"));
        PrStringView url = prFetchUrl(fetch);
        probe->url.assign(url);
    }
    uint8_t chunk[64];
    for (size_t got = prFetchRead(fetch, chunk, sizeof(chunk)); got != 0; got =
            prFetchRead(fetch, chunk, sizeof(chunk)))
        probe->body.append(PrStringView(reinterpret_cast<const char*>(chunk), got));
    if (event == PrFetchEvent_End || event == PrFetchEvent_Fail) {
        probe->error = prFetchError(fetch);
        probe->timing = prFetchTiming(fetch);
        prFetchDestroy(fetch);
        probe->fetch = nullptr;
    }
}

// A clock that a host steps, apart from the system's monotonic clock.
struct SteppedClock {
    double time;
};

double steppedNow(void* PR_NULLABLE context) {
    return static_cast<SteppedClock*>(context)->time;
}

void start(PrFetchNetwork* fetcher, Probe* probe, const char* url) {
    PrFetchRequestDesc desc{.url = url};
    REQUIRE(prFetchCreate(fetcher, &desc, probeEvent, probe, &probe->fetch) == PrStatus_Ok);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an intercepting fetcher asks its host on the loop, and delivers the host's answer") {
    PrNet* net = prNetNullCreate();
    Host host{};
    PrFetchInterceptDesc desc{.net = net, .request = answer, .context = &host};
    PrFetchNetwork* fetcher = prFetchInterceptCreate(&desc);
    Probe ok{};
    start(fetcher, &ok, "http://example.com/page#fragment");
    Probe failed{};
    start(fetcher, &failed, "http://example.com/fail");
    CHECK(host.asked.isEmpty());
    CHECK(prNetNullRun(net));
    CHECK(host.asked == Array<String>({"http://example.com/page", "http://example.com/fail"}));
    CHECK(ok.events == Array<PrFetchEvent>({PrFetchEvent_Response, PrFetchEvent_Readable, PrFetchEvent_End}));
    CHECK(ok.status == 200);
    CHECK(ok.contentType == "text/plain");
    CHECK(ok.body == "http://example.com/page");
    CHECK(ok.url == "http://example.com/page");
    CHECK(failed.events == Array<PrFetchEvent>({PrFetchEvent_Fail}));
    CHECK(failed.error == PrNetError_Refused);
    prFetchNetworkDestroy(fetcher);
    prNetDestroy(net);
}

TEST_CASE("an intercepting fetcher delivers an answer that the host gives later, and frees a request whose fetch is gone") {
    PrNet* net = prNetNullCreate();
    Host host{};
    PrFetchInterceptDesc desc{.net = net, .request = answer, .context = &host};
    PrFetchNetwork* fetcher = prFetchInterceptCreate(&desc);
    Probe later{};
    start(fetcher, &later, "http://example.com/later");
    prNetNullRun(net);
    REQUIRE(host.held != nullptr);
    CHECK(later.events.isEmpty());
    prFetchInterceptRequestFail(host.held, PrNetError_TimedOut);
    CHECK(later.error == PrNetError_TimedOut);
    Probe abandoned{};
    start(fetcher, &abandoned, "http://example.com/later");
    prNetNullRun(net);
    prFetchDestroy(abandoned.fetch);
    PrFetchInterceptResponse response{.status = 200};
    prFetchInterceptRequestRespond(host.held, &response);
    CHECK(abandoned.events.isEmpty());
    Probe unasked{};
    start(fetcher, &unasked, "http://example.com/page");
    prFetchDestroy(unasked.fetch);
    prNetNullRun(net);
    CHECK(host.asked.count() == 2);
    prFetchNetworkDestroy(fetcher);
    prNetDestroy(net);
}

TEST_CASE("an intercepting fetcher passes the requests that its host passes on to the next fetcher") {
    PrNet* net = prNetNullCreate();
    PrFetchInterceptDesc nextDesc{.net = net, .request = answerNext};
    PrFetchNetwork* next = prFetchInterceptCreate(&nextDesc);
    Host host{};
    PrFetchInterceptDesc desc{.net = net, .request = answer, .context = &host, .next = next};
    PrFetchNetwork* fetcher = prFetchInterceptCreate(&desc);
    Probe passed{};
    start(fetcher, &passed, "http://example.com/next");
    prNetNullRun(net);
    CHECK(passed.events == Array<PrFetchEvent>({PrFetchEvent_Response, PrFetchEvent_End}));
    CHECK(passed.status == 404);
    CHECK(passed.type == PrFetchResponseType_Opaque);
    prFetchNetworkDestroy(fetcher);
    prFetchNetworkDestroy(next);
    prNetDestroy(net);
}

TEST_CASE("a fetch's moments are on its fetcher's clock, which an intercepting fetcher takes from the next without one") {
    PrNet* net = prNetNullCreate();
    SteppedClock clock{.time = 1e9};
    PrFetchInterceptDesc nextDesc{.net = net, .clock = {.now = steppedNow, .context = &clock}, .request = answerNext};
    PrFetchNetwork* next = prFetchInterceptCreate(&nextDesc);
    Host host{};
    PrFetchInterceptDesc desc{.net = net, .request = answer, .context = &host, .next = next};
    PrFetchNetwork* fetcher = prFetchInterceptCreate(&desc);
    CHECK(prFetchNetworkNow(next) == 1e9);
    CHECK(prFetchNetworkNow(fetcher) == 1e9);
    Probe answered{};
    start(fetcher, &answered, "http://example.com/page");
    clock.time += 250;
    prNetNullRun(net);
    CHECK(answered.timing.startTime == 1e9);
    CHECK(answered.timing.requestStart == 1e9 + 250);
    CHECK(answered.timing.endTime == 1e9 + 250);
    // Without a clock, a fetcher with no next one measures on the system's monotonic clock.
    PrFetchInterceptDesc alone{.net = net, .request = answer, .context = &host};
    PrFetchNetwork* system = prFetchInterceptCreate(&alone);
    double before = prTimeMonotonicMilliseconds();
    double now = prFetchNetworkNow(system);
    CHECK(now >= before);
    CHECK(now <= prTimeMonotonicMilliseconds());
    prFetchNetworkDestroy(system);
    prFetchNetworkDestroy(fetcher);
    prFetchNetworkDestroy(next);
    prNetDestroy(net);
}

TEST_CASE("a host's answer may give the URL that redirects left its response at") {
    PrNet* net = prNetNullCreate();
    Host host{};
    PrFetchInterceptDesc desc{.net = net, .request = answer, .context = &host};
    PrFetchNetwork* fetcher = prFetchInterceptCreate(&desc);
    Probe moved{};
    start(fetcher, &moved, "http://example.com/moved");
    CHECK(prNetNullRun(net));
    CHECK(moved.status == 200);
    CHECK(moved.url == "http://example.com/moved/here");
    prFetchNetworkDestroy(fetcher);
    prNetDestroy(net);
}

TEST_CASE("a host's answer passes main fetch's CORS, resource policy and MIME type checks, or the fetch fails") {
    PrNet* net = prNetNullCreate();
    struct Answer {
        PrFetchResponseType type;
        PrFetchHeader headers[2];
        uint32_t headerCount;
    };
    Answer given{};
    PrFetchInterceptDesc desc{
        .net = net,
        .request = [](void* PR_NULLABLE context, PrFetchInterceptRequest* request) {
            Answer* answer = static_cast<Answer*>(context);
            PrFetchInterceptResponse response{
                .status = 200,
                .type = answer->type,
                .headers = answer->headers,
                .headerCount = answer->headerCount,
            };
            prFetchInterceptRequestRespond(request, &response);
        },
        .context = &given,
    };
    PrFetchNetwork* fetcher = prFetchInterceptCreate(&desc);
    auto fetchWith = [&](Answer answer, PrFetchDestination destination, PrFetchEmbedderPolicy policy) {
        given = answer;
        Probe probe{};
        PrFetchRequestDesc request{
            .url = "https://other.test/x",
            .destination = destination,
            .origin = "https://example.test",
            .embedderPolicy = policy,
        };
        REQUIRE(prFetchCreate(fetcher, &request, probeEvent, &probe, &probe.fetch) == PrStatus_Ok);
        prNetNullRun(net);
        return probe.error;
    };
    constexpr PrFetchDestination kEmpty = PrFetchDestination_Empty;
    constexpr PrFetchEmbedderPolicy kNone = PrFetchEmbedderPolicy_UnsafeNone;
    // A CORS response must allow the request's origin.
    CHECK(fetchWith({.type = PrFetchResponseType_Cors}, kEmpty, kNone) == PrNetError_Blocked);
    CHECK(fetchWith({PrFetchResponseType_Cors, {{"Access-Control-Allow-Origin", "*"}}, 1}, kEmpty, kNone) ==
        PrNetError_None);
    // An opaque response must pass the client's embedder policy.
    CHECK(fetchWith({.type = PrFetchResponseType_Opaque}, kEmpty, PrFetchEmbedderPolicy_RequireCorp) ==
        PrNetError_Blocked);
    CHECK(fetchWith({PrFetchResponseType_Opaque, {{"Cross-Origin-Resource-Policy", "cross-origin"}}, 1}, kEmpty,
        PrFetchEmbedderPolicy_RequireCorp) == PrNetError_None);
    // A script that opts out of sniffing must have a JavaScript type.
    Answer text{PrFetchResponseType_Basic, {{"Content-Type", "text/plain"}, {"X-Content-Type-Options", "nosniff"}}, 2};
    CHECK(fetchWith(text, PrFetchDestination_Script, kNone) == PrNetError_Blocked);
    CHECK(fetchWith(text, kEmpty, kNone) == PrNetError_None);
    prFetchNetworkDestroy(fetcher);
    prNetDestroy(net);
}
