#include "pr/array.h"
#include "pr/http.h"
#include "pr/http_select.h"
#include "pr/net_sockets.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/tls.h"
#include "pr/tls_select.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/net_peer.h"
#include "tools/harness/wait.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestHttpCApi(void);

namespace pr_impl {

using namespace pr;

namespace {

// A backend under test, and what its header says that it cannot do.
struct Backend {
    PrHttpBackend backend;
    String name;
    bool connects;              // true if it makes its connections itself, as the source's settings say
};

// The backends that the build has. Android's connects through the system.
Array<Backend> backends() {
    Array<Backend> found;
    for (PrHttpBackend backend = PrHttpBackend_Default + 1; backend < PrHttpBackend_Count; ++backend) {
        if (prBackendIsBuilt(prHttpSelectInterface(), backend)) {
            PrStringView name = prBackendName(prHttpSelectInterface(), backend);
            found.push(Backend{backend, String(name), backend != PrHttpBackend_Android});
        }
    }
    return found;
}

// The network, the peer and the source of exchanges of one test. The source trusts the peer's CA.
struct Fixture {
    PrNet* net;
    PrTls* PR_NULLABLE tls;
    PrHttp* http;
    NetPeer peer;
    PrByteView anchor;
};

// Opens the fixture's source with `backend`, as `desc` describes it, over the fixture's network on `clock` and its TLS,
// trusting the peer's CA.
bool open(Fixture* fixture, const Backend& backend, PrHttpDesc desc = {}, const PrClock* clock = manualClock()) {
    if (!netPeerOpen(&fixture->peer)) {
        FAIL("the tests of lib/http need tools/harness/net_peer.py's servers: ./dev.sh test http");
        return false;
    }
    fixture->net = prNetSocketsCreate(clock);
    fixture->tls = prTlsCreate(PrTlsBackend_Default, fixture->net);
    fixture->anchor = prBlobBytes(fixture->peer.ca);
    desc.net = fixture->net;
    desc.tls = fixture->tls;
    desc.anchors = &fixture->anchor;
    desc.anchorCount = 1;
    fixture->http = prHttpCreate(backend.backend, &desc);
    REQUIRE(fixture->http != nullptr);
    return true;
}

void reset(Fixture* fixture) {
    prNetPostBlocking(fixture->net, [](void* PR_NULLABLE http) {
        prHttpDestroy(static_cast<PrHttp*>(http));
    }, fixture->http);
    prTlsDestroy(fixture->tls);
    prNetDestroy(fixture->net);
    netPeerReset(&fixture->peer);
}

// A header of a response, as it arrived.
struct Header {
    String name;
    String value;
};

// One exchange run from a test's thread, and what it received, which the loop writes before it opens `done`.
struct Probe {
    PrHttp* http;
    String url;
    String method;
    String body;
    PrHttpExchange* PR_NULLABLE exchange;
    NetLatch done;
    Array<PrHttpEvent> events;
    uint16_t status;
    Array<Header> headers;
    String received;
    PrNetError error;
};

void probeEvent(void* PR_NULLABLE context, PrHttpExchange* exchange, PrHttpEvent event) {
    Probe* probe = static_cast<Probe*>(context);
    probe->events.push(event);
    if (event == PrHttpEvent_Response) {
        probe->status = prHttpExchangeStatus(exchange);
        for (uint32_t i = 0; i < prHttpExchangeHeaderCount(exchange); ++i) {
            PrHttpHeader header = prHttpExchangeHeader(exchange, i);
            probe->headers.push(Header{.name = header.name, .value = header.value});
        }
    }
    uint8_t chunk[4096];
    for (size_t got = prHttpExchangeRead(exchange, chunk, sizeof(chunk)); got != 0;
            got = prHttpExchangeRead(exchange, chunk, sizeof(chunk)))
        probe->received.append(PrStringView{reinterpret_cast<const char*>(chunk), got});
    if (event == PrHttpEvent_End || event == PrHttpEvent_Fail) {
        probe->error = prHttpExchangeError(exchange);
        prHttpExchangeDestroy(exchange);
        probe->exchange = nullptr;
        netLatchOpen(&probe->done);
    }
}

void startProbe(void* PR_NULLABLE context) {
    Probe* probe = static_cast<Probe*>(context);
    PrHttpRequestDesc desc{
        .method = probe->method.isEmpty() ? PrStringView{} : PrStringView(probe->method),
        .url = probe->url,
        .body = prStringBytes(probe->body),
        .event = probeEvent,
        .context = probe,
    };
    if (prHttpExchangeCreate(probe->http, &desc, &probe->exchange) != PrStatus_Ok)
        netLatchOpen(&probe->done);
}

// Runs an exchange for `url` with `method` and `body`, and waits until it ends or fails.
void run(Fixture* fixture, Probe* probe, PrStringView url, PrStringView method = "", PrStringView body = "") {
    probe->http = fixture->http;
    probe->url = url;
    probe->method = method;
    probe->body = body;
    netLatchInit(&probe->done);
    prNetPost(fixture->net, startProbe, probe);
    netLatchWait(&probe->done);
    netLatchReset(&probe->done);
}

// Moves the network's clock ahead by `milliseconds`, and returns once the loop ran the timers that came due.
void advance(Fixture* fixture, PrClock* clock, double milliseconds) {
    prClockManualAdvance(clock, milliseconds);
    prNetClockMoved(fixture->net);
    // The loop runs the timers that are due after each turn's tasks, so a turn after the one that saw the clock move
    // runs after them.
    prNetPostBlocking(fixture->net, [](void* PR_NULLABLE) {}, nullptr);
    prNetPostBlocking(fixture->net, [](void* PR_NULLABLE) {}, nullptr);
}

// Starts an exchange for `url` without waiting for it to end.
void start(Fixture* fixture, Probe* probe, PrStringView url) {
    probe->http = fixture->http;
    probe->url = url;
    netLatchInit(&probe->done);
    prNetPostBlocking(fixture->net, startProbe, probe);
}

// Returns whether `holds` returns true of the probe, which it reads on the loop, as the loop writes it.
template <typename Holds>
bool onLoop(Fixture* fixture, Holds holds) {
    struct Call {
        Holds* holds;
        bool result;
    } call{.holds = &holds, .result = false};
    prNetPostBlocking(fixture->net, [](void* PR_NULLABLE context) {
        Call* c = static_cast<Call*>(context);
        c->result = (*c->holds)();
    }, &call);
    return call.result;
}

// Checks that the exchange that `probe` started, whose server went silent, fails as its timeout passes and not before.
// The timeout counts from the client's last progress, no earlier than the time that the clock reads now. The client may
// still be connecting or writing its request once the clock is short of the timeout by a millisecond, so the clock then
// moves by the timeout until the exchange fails.
void checkTimesOut(Fixture* fixture, PrClock* clock, Probe* probe, double timeout) {
    advance(fixture, clock, timeout - 1);
    CHECK(onLoop(fixture, [&] { return probe->exchange != nullptr; }));
    waitUntil([&] {
        advance(fixture, clock, timeout);
        return onLoop(fixture, [&] { return probe->exchange == nullptr; });
    });
    netLatchWait(&probe->done);
    netLatchReset(&probe->done);
    CHECK(probe->events.last() == PrHttpEvent_Fail);
    CHECK(probe->error == PrNetError_TimedOut);
}

String headerOf(const Probe& probe, const char* name) {
    for (const Header& header : probe.headers) {
        if (header.name == name)
            return header.value;
    }
    return "";
}

// Returns which of its connection's requests the response answered, from 1, as the peer counts them.
uint32_t requestOf(const Probe& probe) {
    uint32_t request = 0;
    String text = headerOf(probe, "X-Requests");
    for (char digit : text)
        request = request * 10 + uint32_t(digit - '0');
    return request;
}

String urlOf(uint16_t port, const char* path, const char* scheme = "http") {
    return format("{}://localhost:{}{}", scheme, port, path);
}

// Exchanges made at once on the loop, each destroyed as its response arrives, as a cache that revalidates does with a
// 304. The loop writes the results before it opens `done`.
struct Abandoned {
    PrHttp* http;
    String url;
    uint32_t count;
    uint32_t answered;
    uint32_t reused;                // the responses that a connection carried after another
    NetLatch done;
};

void abandonedEvent(void* PR_NULLABLE context, PrHttpExchange* exchange, PrHttpEvent event) {
    Abandoned* batch = static_cast<Abandoned*>(context);
    if (event == PrHttpEvent_Response) {
        for (uint32_t i = 0; i < prHttpExchangeHeaderCount(exchange); ++i) {
            PrHttpHeader header = prHttpExchangeHeader(exchange, i);
            if (header.name == "X-Requests" && header.value != "1")
                ++batch->reused;
        }
    }
    prHttpExchangeDestroy(exchange);
    if (++batch->answered == batch->count)
        netLatchOpen(&batch->done);
}

void startAbandoned(void* PR_NULLABLE context) {
    Abandoned* batch = static_cast<Abandoned*>(context);
    for (uint32_t i = 0; i < batch->count; ++i) {
        PrHttpRequestDesc desc{.url = batch->url, .event = abandonedEvent, .context = batch};
        PrHttpExchange* exchange = nullptr;
        REQUIRE(prHttpExchangeCreate(batch->http, &desc, &exchange) == PrStatus_Ok);
    }
}

// An exchange whose client reads a little in each turn of the loop, slower than its server sends.
struct Slow {
    Probe probe;
    PrNet* net;
    bool ended;
    bool posted;
};

void readSlowly(void* PR_NULLABLE context) {
    Slow* slow = static_cast<Slow*>(context);
    slow->posted = false;
    uint8_t chunk[4096];
    size_t got = prHttpExchangeRead(slow->probe.exchange, chunk, sizeof(chunk));
    slow->probe.received.append(PrStringView{reinterpret_cast<const char*>(chunk), got});
    if (got != 0) {
        slow->posted = true;
        prNetPost(slow->net, readSlowly, slow);
    } else if (slow->ended) {
        prHttpExchangeDestroy(slow->probe.exchange);
        netLatchOpen(&slow->probe.done);
    }
}

void slowEvent(void* PR_NULLABLE context, PrHttpExchange*, PrHttpEvent event) {
    Slow* slow = static_cast<Slow*>(context);
    slow->probe.events.push(event);
    slow->ended = event == PrHttpEvent_End || event == PrHttpEvent_Fail;
    if (!slow->posted && event != PrHttpEvent_Response) {
        slow->posted = true;
        prNetPost(slow->net, readSlowly, slow);
    }
}

// The content of the peer's /large.
String largeContent() {
    String expected;
    for (uint32_t i = 0; i < 400000; ++i)
        formatTo(expected, "line {}\n", i);
    return expected;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("http: the public headers compile as C") {
    CHECK(prTestHttpCApi() == 0);
}

TEST_CASE("http: a response framed by its Content-Length arrives with its status and headers") {
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        if (!open(&fixture, backend))
            return;
        Probe probe{};
        run(&fixture, &probe, urlOf(fixture.peer.http, "/hello"));
        CHECK(probe.status == 200);
        CHECK(headerOf(probe, "Content-Type") == "text/plain");
        CHECK(probe.received == "hello");
        REQUIRE(!probe.events.isEmpty());
        CHECK(probe.events[0] == PrHttpEvent_Response);
        CHECK(probe.events.last() == PrHttpEvent_End);
        reset(&fixture);
    }
}

TEST_CASE("http: chunked and connection-delimited content arrive whole") {
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        if (!open(&fixture, backend))
            return;
        Probe chunked{};
        run(&fixture, &chunked, urlOf(fixture.peer.http, "/chunked"));
        CHECK(chunked.received == "chunked body");
        Probe closed{};
        run(&fixture, &closed, urlOf(fixture.peer.http, "/close"));
        CHECK(closed.received == "closed");
        CHECK(closed.events.last() == PrHttpEvent_End);
        reset(&fixture);
    }
}

TEST_CASE("http: a connection that the server keeps open carries the next request to its origin") {
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        if (!open(&fixture, backend))
            return;
        Probe first{};
        run(&fixture, &first, urlOf(fixture.peer.http, "/hello"));
        Probe second{};
        run(&fixture, &second, urlOf(fixture.peer.http, "/hello"));
        CHECK(requestOf(second) == requestOf(first) + 1);
        // A response that ends with its connection leaves no connection to reuse.
        Probe closed{};
        run(&fixture, &closed, urlOf(fixture.peer.http, "/close"));
        Probe after{};
        run(&fixture, &after, urlOf(fixture.peer.http, "/hello"));
        CHECK(after.status == 200);
        // The system may keep other connections to the origin, from another source.
        if (backend.connects) {
            CHECK(requestOf(first) == 1);
            CHECK(requestOf(after) == 1);
        }
        reset(&fixture);
    }
}

TEST_CASE("http: a connection idle for the idle timeout closes, and one idle for less carries the next request") {
    for (const Backend& backend : backends()) {
        if (!backend.connects)
            continue;
        INFO("backend: " << backend.name);
        TestClock clock;
        Fixture fixture{};
        if (!open(&fixture, backend, {.idleTimeout = 1000}, clock.get()))
            return;
        String url = urlOf(fixture.peer.http, "/hello");
        Probe first{};
        run(&fixture, &first, url);
        advance(&fixture, clock.get(), 999);
        Probe kept{};
        run(&fixture, &kept, url);
        CHECK(headerOf(kept, "X-Requests") == "2");
        // The connection's idle time starts again as each exchange leaves it.
        advance(&fixture, clock.get(), 999);
        advance(&fixture, clock.get(), 1);
        Probe after{};
        run(&fixture, &after, url);
        CHECK(headerOf(after, "X-Requests") == "1");
        reset(&fixture);
    }
}

TEST_CASE("http: a new connection past the total closes the connection idle longest, of any origin") {
    for (const Backend& backend : backends()) {
        if (!backend.connects)
            continue;
        INFO("backend: " << backend.name);
        const PrHttpHostRule rule{.host = "*.peer.test", .target = "localhost"};
        Fixture fixture{};
        if (!open(&fixture, backend, {.hostRules = &rule, .hostRuleCount = 1, .totalConnections = 2}))
            return;
        String a = format("http://a.peer.test:{}/hello", fixture.peer.http);
        String b = format("http://b.peer.test:{}/hello", fixture.peer.http);
        String c = format("http://c.peer.test:{}/hello", fixture.peer.http);
        Probe first{};
        run(&fixture, &first, a);
        Probe second{};
        run(&fixture, &second, b);
        // The connection to a.peer.test has been idle longest, so c.peer.test's takes its place.
        Probe third{};
        run(&fixture, &third, c);
        CHECK(third.status == 200);
        Probe kept{};
        run(&fixture, &kept, b);
        CHECK(headerOf(kept, "X-Requests") == "2");
        Probe closed{};
        run(&fixture, &closed, a);
        CHECK(headerOf(closed, "X-Requests") == "1");
        reset(&fixture);
    }
}

TEST_CASE("http: exchanges past the total wait for a connection to be idle") {
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        if (!open(&fixture, backend, {.connectionsPerOrigin = 4, .totalConnections = 1}))
            return;
        // A 304 has no content, so its connection is idle as its head arrives.
        Abandoned batch{.http = fixture.http, .url = urlOf(fixture.peer.http, "/not-modified"), .count = 8};
        netLatchInit(&batch.done);
        prNetPost(fixture.net, startAbandoned, &batch);
        netLatchWait(&batch.done);
        netLatchReset(&batch.done);
        CHECK(batch.answered == batch.count);
        // One connection carried every exchange, which may be one that the system kept from another source.
        CHECK(batch.reused >= batch.count - 1);
        reset(&fixture);
    }
}

TEST_CASE("http: an exchange that the limit of its origin holds back waits, and is counted until it connects") {
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        TestClock clock;
        if (!open(&fixture, backend, {.connectionsPerOrigin = 1, .timeout = 300}, clock.get()))
            return;
        // The source tries to connect each exchange at the loop's next turn, which runs before the check's. The first
        // takes the origin's one connection, and its server never answers.
        Probe unanswered{};
        start(&fixture, &unanswered, urlOf(fixture.peer.http, "/unanswered"));
        CHECK(onLoop(&fixture, [&] { return prHttpWaitingCount(fixture.http) == 0; }));
        Probe held{};
        start(&fixture, &held, urlOf(fixture.peer.http, "/hello"));
        CHECK(onLoop(&fixture, [&] { return prHttpWaitingCount(fixture.http) == 1; }));
        // The connection is the second's once the first fails.
        checkTimesOut(&fixture, clock.get(), &unanswered, 300);
        netLatchWait(&held.done);
        netLatchReset(&held.done);
        CHECK(held.status == 200);
        CHECK(onLoop(&fixture, [&] { return prHttpWaitingCount(fixture.http) == 0; }));
        reset(&fixture);
    }
}

TEST_CASE("http: a 204 that declares content leaves its connection to no other request") {
    for (const Backend& backend : backends()) {
        if (!backend.connects)
            continue;
        INFO("backend: " << backend.name);
        Fixture fixture{};
        if (!open(&fixture, backend))
            return;
        Probe empty{};
        run(&fixture, &empty, urlOf(fixture.peer.http, "/no-content-sent"));
        CHECK(empty.status == 204);
        CHECK(empty.received.isEmpty());
        // The content that the server sends after the head would otherwise be taken for the head of this response.
        Probe after{};
        run(&fixture, &after, urlOf(fixture.peer.http, "/hello"));
        CHECK(after.status == 200);
        CHECK(after.received == "hello");
        CHECK(headerOf(after, "X-Requests") == "1");
        reset(&fixture);
    }
}

TEST_CASE("http: exchanges destroyed as their 304s arrive leave their connections to the exchanges waiting for them") {
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        if (!open(&fixture, backend))
            return;
        // More exchanges than an origin's connections, so most wait for a connection that an earlier one leaves.
        Abandoned batch{.http = fixture.http, .url = urlOf(fixture.peer.http, "/not-modified"), .count = 24};
        netLatchInit(&batch.done);
        prNetPost(fixture.net, startAbandoned, &batch);
        netLatchWait(&batch.done);
        netLatchReset(&batch.done);
        CHECK(batch.answered == batch.count);
        // A 304 has no content, so its connection carries the next request.
        CHECK(batch.reused != 0);
        reset(&fixture);
    }
}

TEST_CASE("http: exchanges destroyed as their redirects of no content arrive leave their connections to others") {
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        if (!open(&fixture, backend))
            return;
        // A client that follows a redirect abandons it at its head. Its content is a length of zero, so it is whole.
        Abandoned batch{.http = fixture.http, .url = urlOf(fixture.peer.http, "/redirect"), .count = 24};
        netLatchInit(&batch.done);
        prNetPost(fixture.net, startAbandoned, &batch);
        netLatchWait(&batch.done);
        netLatchReset(&batch.done);
        CHECK(batch.answered == batch.count);
        CHECK(batch.reused != 0);
        reset(&fixture);
    }
}

TEST_CASE("http: a request that a kept connection drops is sent again on a new connection, not another kept one") {
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        if (!open(&fixture, backend))
            return;
        // Two kept connections, each of which the server closes as the next request reaches it.
        Abandoned kept{.http = fixture.http, .url = urlOf(fixture.peer.http, "/once"), .count = 2};
        netLatchInit(&kept.done);
        prNetPost(fixture.net, startAbandoned, &kept);
        netLatchWait(&kept.done);
        netLatchReset(&kept.done);
        REQUIRE(kept.answered == 2);
        // The request goes on one of them, which drops it. Sent again on the other, it would be dropped again.
        Probe probe{};
        run(&fixture, &probe, urlOf(fixture.peer.http, "/once"));
        CHECK(probe.error == PrNetError_None);
        CHECK(probe.status == 200);
        reset(&fixture);
    }
}

TEST_CASE("http: content beyond the buffers arrives whole") {
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        if (!open(&fixture, backend))
            return;
        Probe probe{};
        run(&fixture, &probe, urlOf(fixture.peer.http, "/large"));
        String expected = largeContent();
        CHECK(probe.received.count() == expected.count());
        CHECK(probe.received == expected);
        reset(&fixture);
    }
}

TEST_CASE("http: a client slower than its server receives the content whole") {
    String expected = largeContent();
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        if (!open(&fixture, backend))
            return;
        Slow slow{.probe = {.http = fixture.http, .url = urlOf(fixture.peer.http, "/large")}, .net = fixture.net};
        netLatchInit(&slow.probe.done);
        prNetPost(fixture.net, [](void* PR_NULLABLE context) {
            Slow* s = static_cast<Slow*>(context);
            PrHttpRequestDesc desc{.url = s->probe.url, .event = slowEvent, .context = s};
            REQUIRE(prHttpExchangeCreate(s->probe.http, &desc, &s->probe.exchange) == PrStatus_Ok);
        }, &slow);
        netLatchWait(&slow.probe.done);
        netLatchReset(&slow.probe.done);
        CHECK(slow.probe.events.last() == PrHttpEvent_End);
        CHECK(slow.probe.received.count() == expected.count());
        CHECK(slow.probe.received == expected);
        reset(&fixture);
    }
}

TEST_CASE("http: an exchange abandoned in its content leaves the source to others") {
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        if (!open(&fixture, backend, {.connectionsPerOrigin = 1}))
            return;
        Abandoned batch{.http = fixture.http, .url = urlOf(fixture.peer.http, "/large"), .count = 4};
        netLatchInit(&batch.done);
        prNetPost(fixture.net, startAbandoned, &batch);
        netLatchWait(&batch.done);
        netLatchReset(&batch.done);
        Probe after{};
        run(&fixture, &after, urlOf(fixture.peer.http, "/hello"));
        CHECK(after.status == 200);
        CHECK(after.received == "hello");
        reset(&fixture);
    }
}

TEST_CASE("http: a redirect and an error status are responses, and content codings arrive as they were sent") {
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        if (!open(&fixture, backend))
            return;
        Probe redirect{};
        run(&fixture, &redirect, urlOf(fixture.peer.http, "/redirect"));
        CHECK(redirect.status == 302);
        CHECK(headerOf(redirect, "Location") == "/hello");
        Probe missing{};
        run(&fixture, &missing, urlOf(fixture.peer.http, "/missing"));
        CHECK(missing.status == 404);
        CHECK(missing.received == "missing");
        Probe encoded{};
        run(&fixture, &encoded, urlOf(fixture.peer.http, "/gzip"));
        CHECK(headerOf(encoded, "Content-Encoding") == "gzip");
        CHECK(encoded.received.count() > 2);
        CHECK(prStringSlice(encoded.received, 0, 2) == "\x1f\x8b");
        reset(&fixture);
    }
}

TEST_CASE("http: HEAD has no content, and POST sends its body") {
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        if (!open(&fixture, backend))
            return;
        Probe head{};
        run(&fixture, &head, urlOf(fixture.peer.http, "/hello"), "HEAD");
        CHECK(head.status == 200);
        CHECK(head.received.isEmpty());
        CHECK(head.events.last() == PrHttpEvent_End);
        Probe post{};
        run(&fixture, &post, urlOf(fixture.peer.http, "/echo"), "POST", "posted body");
        CHECK(post.status == 200);
        CHECK(post.received == "posted body");
        Probe empty{};
        run(&fixture, &empty, urlOf(fixture.peer.http, "/echo"), "POST");
        CHECK(empty.status == 200);
        CHECK(empty.received.isEmpty());
        CHECK(empty.events.last() == PrHttpEvent_End);
        String content = largeContent();
        Probe large{};
        run(&fixture, &large, urlOf(fixture.peer.http, "/echo"), "POST", content);
        CHECK(large.status == 200);
        CHECK(large.received == content);
        reset(&fixture);
    }
}

TEST_CASE("http: https runs over the TLS source's sessions") {
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        if (!open(&fixture, backend))
            return;
        if (fixture.tls == nullptr && backend.connects) {
            reset(&fixture);
            continue;
        }
        Probe first{};
        run(&fixture, &first, urlOf(fixture.peer.https, "/chunked", "https"));
        CHECK(first.status == 200);
        CHECK(first.received == "chunked body");
        Probe second{};
        run(&fixture, &second, urlOf(fixture.peer.https, "/hello", "https"));
        CHECK(headerOf(second, "X-Requests") == "2");
        reset(&fixture);
    }
}

TEST_CASE("http: a host rule connects a host elsewhere, and the request keeps its host") {
    for (const Backend& backend : backends()) {
        if (!backend.connects)
            continue;
        INFO("backend: " << backend.name);
        // The peer's ports are known once it runs, so the rules are made from a first fixture's peer.
        Fixture probe{};
        if (!open(&probe, backend))
            return;
        uint16_t http = probe.peer.http;
        uint16_t https = probe.peer.https;
        reset(&probe);
        const PrHttpHostRule rules[] = {
            {.host = "PEER.test", .port = 80, .target = "127.0.0.1", .targetPort = http},
            {.host = "*.any.test", .target = "localhost"},
            {.host = "secure.test", .target = "localhost", .targetPort = https},
        };
        Fixture fixture{};
        if (!open(&fixture, backend, {.hostRules = rules, .hostRuleCount = 3}))
            return;
        Probe mapped{};
        run(&fixture, &mapped, "http://peer.test/headers");
        CHECK(mapped.status == 200);
        CHECK(headerOf(mapped, "X-Host") == "peer.test");
        // A rule without a port keeps the request's port, and a wildcard matches each subdomain of its name.
        Probe kept{};
        run(&fixture, &kept, urlOf(fixture.peer.http, "/headers").replace(7, 9, "www.Any.test"));
        CHECK(kept.status == 200);
        CHECK(headerOf(kept, "X-Host") == format("www.any.test:{}", fixture.peer.http));
        // A rule's port applies only to that port, a wildcard does not match its own name, and a name without a rule
        // has no address.
        Probe other{};
        run(&fixture, &other, "http://peer.test:81/headers");
        CHECK(other.events.last() == PrHttpEvent_Fail);
        Probe bare{};
        run(&fixture, &bare, urlOf(fixture.peer.http, "/headers").replace(7, 9, "any.test"));
        CHECK(bare.events.last() == PrHttpEvent_Fail);
        // TLS verifies the request's host, which the peer's certificate does not name.
        if (fixture.tls != nullptr) {
            Probe secure{};
            run(&fixture, &secure, "https://secure.test/hello");
            CHECK(secure.events.last() == PrHttpEvent_Fail);
            CHECK(secure.error == PrNetError_Protocol);
        }
        reset(&fixture);
    }
}

TEST_CASE("http: a server that goes silent before its response or in its content fails the exchange in time") {
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        TestClock clock;
        if (!open(&fixture, backend, {.timeout = 300}, clock.get()))
            return;
        // The server reads the request and never answers.
        Probe unanswered{};
        start(&fixture, &unanswered, urlOf(fixture.peer.http, "/unanswered"));
        checkTimesOut(&fixture, clock.get(), &unanswered, 300);
        CHECK(unanswered.events.count() == 1);
        // The server answers half of the content and goes silent.
        Probe stalled{};
        start(&fixture, &stalled, urlOf(fixture.peer.http, "/stalled"));
        waitUntil([&] { return onLoop(&fixture, [&] { return stalled.received == "half-"; }); });
        checkTimesOut(&fixture, clock.get(), &stalled, 300);
        CHECK(stalled.status == 200);
        CHECK(stalled.received == "half-");
        // The source goes on with other exchanges.
        Probe hello{};
        run(&fixture, &hello, urlOf(fixture.peer.http, "/hello"));
        CHECK(hello.status == 200);
        reset(&fixture);
    }
}

TEST_CASE("http: a source that connects only to public addresses refuses a host on the user's own network") {
    for (const Backend& backend : backends()) {
        if (!backend.connects)
            continue;
        INFO("backend: " << backend.name);
        Fixture fixture{};
        // A rule cannot point a public name at a local host either.
        PrHttpHostRule rule{.host = "public.example", .target = "localhost"};
        if (!open(&fixture, backend, {.hostRules = &rule, .hostRuleCount = 1, .publicOnly = true}))
            return;
        const char* const kUrls[] = {
            "http://localhost:{}/hello", "http://127.0.0.1:{}/hello", "http://[::1]:{}/hello",
            "http://public.example:{}/hello",
        };
        for (const char* url : kUrls) {
            INFO(url);
            Probe probe{};
            run(&fixture, &probe, format(url, fixture.peer.http));
            CHECK(probe.events.count() == 1);
            CHECK(probe.events.last() == PrHttpEvent_Fail);
            CHECK(probe.error == PrNetError_Blocked);
        }
        Probe unknown{};
        run(&fixture, &unknown, "http://pr-http-test.invalid/");
        CHECK(unknown.error == PrNetError_NameNotResolved);
        reset(&fixture);
    }
}

TEST_CASE("http: a refused connection fails, and a URL that is not http is not supported") {
    for (const Backend& backend : backends()) {
        INFO("backend: " << backend.name);
        Fixture fixture{};
        if (!open(&fixture, backend))
            return;
        Probe refused{};
        // At 127.0.0.1 alone, where localhost would be refused at ::1 too, which takes Windows two seconds an address.
        run(&fixture, &refused, format("http://127.0.0.1:{}/", fixture.peer.closed));
        CHECK(refused.events.count() == 1);
        CHECK(refused.events.last() == PrHttpEvent_Fail);
        CHECK(refused.error == PrNetError_Refused);
        Probe unknown{};
        run(&fixture, &unknown, "http://pr-http-test.invalid/");
        CHECK(unknown.error == PrNetError_NameNotResolved);
        // A server's certificate that no root of the source's vouches for.
        Probe untrusted{};
        run(&fixture, &untrusted, urlOf(fixture.peer.tlsUntrusted, "/", "https"));
        CHECK(untrusted.error == PrNetError_Protocol);
        Probe other{};
        run(&fixture, &other, "ftp://localhost/");
        CHECK(other.events.isEmpty());
        reset(&fixture);
    }
}

TEST_CASE("http: a source that cannot connect as it is asked to is not made") {
    for (const Backend& backend : backends()) {
        if (backend.connects)
            continue;
        INFO("backend: " << backend.name);
        PrNet* net = prNetSocketsCreate(manualClock());
        const PrHttpHostRule rule{.host = "peer.test", .target = "localhost"};
        PrHttpDesc ruled{.net = net, .hostRules = &rule, .hostRuleCount = 1};
        CHECK(prHttpCreate(backend.backend, &ruled) == nullptr);
        PrHttpDesc guarded{.net = net, .publicOnly = true};
        CHECK(prHttpCreate(backend.backend, &guarded) == nullptr);
        prNetDestroy(net);
    }
}
