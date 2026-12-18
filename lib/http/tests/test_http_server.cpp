#include "pr/array.h"
#include "pr/http.h"
#include "pr/http_select.h"
#include "pr/http_server.h"
#include "pr/net_sockets.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/thread.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/net_peer.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

using namespace pr;

namespace {

// A server on the loopback, whose requests the test's routes answer on the loop. `held` keeps the exchanges of /later,
// which no response ends, and `closed` counts the exchanges whose connections closed first.
struct Fixture {
    PrNet* net = nullptr;
    PrHttpServer* PR_NULLABLE server = nullptr;
    uint16_t port = 0;
    Array<PrHttpServerExchange*> held;
    uint32_t closed = 0;
};

void answer(void* PR_NULLABLE context, PrHttpServerExchange* exchange) {
    Fixture* fixture = static_cast<Fixture*>(context);
    PrStringView target = prHttpServerExchangeTarget(exchange);
    PrStringView method = prHttpServerExchangeMethod(exchange);
    if (prStringStartsWith(target, "/echo")) {
        const PrHttpHeader headers[] = {{"X-Method", method}, {"X-Target", target}};
        prHttpServerRespond(exchange, 200, headers, 2, prHttpServerExchangeContent(exchange));
    } else if (target == "/stream") {
        const PrHttpHeader type{"Content-Type", "text/event-stream"};
        prHttpServerBegin(exchange, 200, &type, 1);
        prHttpServerWrite(exchange, prStringBytes("data: one\n\n"));
        prHttpServerWrite(exchange, prStringBytes("data: two\n\n"));
        prHttpServerEnd(exchange);
    } else if (target == "/later") {
        fixture->held.push(exchange);
    } else {
        prHttpServerRespond(exchange, 404, nullptr, 0, prStringBytes("missing"));
    }
}

void closed(void* PR_NULLABLE context, PrHttpServerExchange* exchange) {
    Fixture* fixture = static_cast<Fixture*>(context);
    ++fixture->closed;
    fixture->held.removeFirst(exchange);
}

void open(Fixture* fixture, size_t maxContentBytes = 0) {
    fixture->net = prNetSocketsCreate(manualClock());
    struct Start {
        Fixture* fixture;
        size_t maxContentBytes;
    };
    Start start{fixture, maxContentBytes};
    prNetPostBlocking(fixture->net, [](void* PR_NULLABLE context) {
        Start* task = static_cast<Start*>(context);
        Fixture* f = task->fixture;
        PrHttpServerDesc desc{
            .net = f->net,
            .host = "127.0.0.1",
            .maxContentBytes = task->maxContentBytes,
            .request = answer,
            .closed = closed,
            .context = f,
        };
        REQUIRE(prHttpServerCreate(&desc, &f->server) == PrStatus_Ok);
        f->port = prHttpServerPort(f->server);
    }, &start);
}

void reset(Fixture* fixture) {
    prNetPostBlocking(fixture->net, [](void* PR_NULLABLE context) {
        Fixture* f = static_cast<Fixture*>(context);
        prHttpServerDestroy(f->server);
        f->server = nullptr;
    }, fixture);
    prNetDestroy(fixture->net);
}

// Where a raw probe connects.
struct Target {
    PrStringView host;
    uint16_t port;
};

PrStatus openTcp(void* PR_NULLABLE context, PrNet* net, PrNetStreamFn event, void* eventContext,
        PrNetStream* PR_NULLABLE* PR_NONNULL out) {
    const Target* target = static_cast<const Target*>(context);
    PrNetConnectDesc desc{.host = target->host, .port = target->port, .event = event, .context = eventContext};
    return prNetConnect(net, &desc, out);
}

// Sends `request` as raw bytes, ends the connection's sending side, and returns all that the server sent until it
// closed.
String exchangeRaw(Fixture* fixture, PrStringView request) {
    Target target{"127.0.0.1", fixture->port};
    NetProbe probe{};
    NetProbeScript script{.open = openTcp, .context = &target, .payload = prStringBytes(request), .finish = true};
    netProbeRun(&probe, fixture->net, &script);
    CHECK(probe.status == PrStatus_Ok);
    CHECK(probe.error == PrNetError_None);
    String received(PrStringView{reinterpret_cast<const char*>(probe.received.data), probe.received.count});
    netProbeReset(&probe);
    return received;
}

// One exchange of lib/http's client, run from the test's thread.
struct Request {
    PrHttp* http;
    String url;
    String method;
    String body;
    NetLatch done;
    uint16_t status = 0;
    String type;
    String received;
};

void requestEvent(void* PR_NULLABLE context, PrHttpExchange* exchange, PrHttpEvent event) {
    Request* request = static_cast<Request*>(context);
    if (event == PrHttpEvent_Response) {
        request->status = prHttpExchangeStatus(exchange);
        for (uint32_t i = 0; i < prHttpExchangeHeaderCount(exchange); ++i) {
            PrHttpHeader header = prHttpExchangeHeader(exchange, i);
            if (prAsciiEqualsFold(header.name, "Content-Type"))
                request->type = header.value;
        }
    }
    uint8_t chunk[4096];
    for (size_t got; (got = prHttpExchangeRead(exchange, chunk, sizeof(chunk))) != 0;)
        request->received.append(PrStringView{reinterpret_cast<const char*>(chunk), got});
    if (event == PrHttpEvent_End || event == PrHttpEvent_Fail) {
        prHttpExchangeDestroy(exchange);
        netLatchOpen(&request->done);
    }
}

void send(Fixture* fixture, PrHttp* http, Request* request) {
    request->http = http;
    netLatchInit(&request->done);
    prNetPost(fixture->net, [](void* PR_NULLABLE context) {
        Request* r = static_cast<Request*>(context);
        PrHttpRequestDesc desc{
            .method = r->method,
            .url = r->url,
            .body = prStringBytes(r->body),
            .event = requestEvent,
            .context = r,
        };
        PrHttpExchange* exchange = nullptr;
        if (prHttpExchangeCreate(r->http, &desc, &exchange) != PrStatus_Ok)
            netLatchOpen(&r->done);
    }, request);
    netLatchWait(&request->done);
    netLatchReset(&request->done);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("http server: lib/http's client sends requests, reads responses whole and streamed, over one connection") {
    Fixture fixture;
    open(&fixture);
    PrHttpDesc desc{.net = fixture.net};
    PrHttp* http = prHttpCreate(PrHttpBackend_Default, &desc);

    Request get{.url = format("http://127.0.0.1:{}/echo?x=1", fixture.port), .method = "GET"};
    send(&fixture, http, &get);
    CHECK(get.status == 200);
    CHECK(get.received.isEmpty());

    Request post{.url = format("http://127.0.0.1:{}/echo", fixture.port), .method = "POST", .body = "hello"};
    send(&fixture, http, &post);
    CHECK(post.status == 200);
    CHECK(post.received == "hello");

    Request stream{.url = format("http://127.0.0.1:{}/stream", fixture.port), .method = "GET"};
    send(&fixture, http, &stream);
    CHECK(stream.status == 200);
    CHECK(stream.type == "text/event-stream");
    CHECK(stream.received == "data: one\n\ndata: two\n\n");

    Request missing{.url = format("http://127.0.0.1:{}/nothing", fixture.port), .method = "GET"};
    send(&fixture, http, &missing);
    CHECK(missing.status == 404);
    CHECK(missing.received == "missing");

    prNetPostBlocking(fixture.net, [](void* PR_NULLABLE context) {
        prHttpDestroy(static_cast<PrHttp*>(context));
    }, http);
    reset(&fixture);
}

TEST_CASE("http server: requests sent ahead are answered in order, and the connection closes once the peer ends") {
    Fixture fixture;
    open(&fixture);
    String received = exchangeRaw(&fixture, "GET /echo HTTP/1.1\r\nHost: a\r\n\r\n"
        "POST /echo/2 HTTP/1.1\r\nHost: a\r\nContent-Length: 2\r\n\r\nhi");
    CHECK(received == "HTTP/1.1 200 OK\r\nX-Method: GET\r\nX-Target: /echo\r\nContent-Length: 0\r\n\r\n"
        "HTTP/1.1 200 OK\r\nX-Method: POST\r\nX-Target: /echo/2\r\nContent-Length: 2\r\n\r\nhi");
    reset(&fixture);
}

TEST_CASE("http server: content may come in chunks, and a response may stream in chunks") {
    Fixture fixture;
    open(&fixture);
    CHECK(exchangeRaw(&fixture, "POST /echo HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n"
        "3\r\nabc\r\n2;name=value\r\nde\r\n0\r\nTrailer: x\r\n\r\n") ==
        "HTTP/1.1 200 OK\r\nX-Method: POST\r\nX-Target: /echo\r\nContent-Length: 5\r\n\r\nabcde");
    CHECK(exchangeRaw(&fixture, "GET /stream HTTP/1.1\r\n\r\n") ==
        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\n\r\n"
        "b\r\ndata: one\n\n\r\nb\r\ndata: two\n\n\r\n0\r\n\r\n");
    // HTTP/1.0 has no chunks: the content runs until the connection closes.
    CHECK(exchangeRaw(&fixture, "GET /stream HTTP/1.0\r\n\r\n") ==
        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\ndata: one\n\ndata: two\n\n");
    reset(&fixture);
}

TEST_CASE("http server: HEAD has no content, and Connection: close ends the connection after its response") {
    Fixture fixture;
    open(&fixture);
    CHECK(exchangeRaw(&fixture, "HEAD /nothing HTTP/1.1\r\n\r\n") ==
        "HTTP/1.1 404 Not Found\r\nContent-Length: 7\r\n\r\n");
    CHECK(exchangeRaw(&fixture, "GET /echo HTTP/1.1\r\nConnection: close\r\n\r\nGET /echo/unread HTTP/1.1\r\n\r\n") ==
        "HTTP/1.1 200 OK\r\nX-Method: GET\r\nX-Target: /echo\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    reset(&fixture);
}

TEST_CASE("http server: a peer that expects to be told to continue is told once") {
    Fixture fixture;
    open(&fixture);
    // The peer ends before it sends the content, so the request never completes.
    CHECK(exchangeRaw(&fixture, "POST /echo HTTP/1.1\r\nExpect: 100-continue\r\nContent-Length: 5\r\n\r\n") ==
        "HTTP/1.1 100 Continue\r\n\r\n");
    reset(&fixture);
}

TEST_CASE("http server: a request that the server cannot read is answered with why, and closes the connection") {
    Fixture fixture;
    open(&fixture, 16);
    auto refused = [](uint16_t status, PrStringView reason) {
        return format("HTTP/1.1 {} {}\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", status, reason);
    };
    CHECK(exchangeRaw(&fixture, "nonsense\r\n\r\n") == refused(400, "Bad Request"));
    CHECK(exchangeRaw(&fixture, "GET / HTTP/2.0\r\n\r\n") == refused(505, "HTTP Version Not Supported"));
    CHECK(exchangeRaw(&fixture, "GET / HTTP/1.1\r\nbad header\r\n\r\n") == refused(400, "Bad Request"));
    CHECK(exchangeRaw(&fixture, "POST / HTTP/1.1\r\nContent-Length: 17\r\n\r\n") == refused(413, "Content Too Large"));
    CHECK(exchangeRaw(&fixture, "POST / HTTP/1.1\r\nTransfer-Encoding: gzip\r\n\r\n") ==
        refused(501, "Not Implemented"));
    String huge = "GET / HTTP/1.1\r\nX: ";
    while (huge.count() < 70 * 1024)
        huge.append("aaaaaaaaaaaaaaaa");
    CHECK(exchangeRaw(&fixture, huge) == refused(431, "Request Header Fields Too Large"));
    reset(&fixture);
}

TEST_CASE("http server: an exchange whose response has not ended hears that its connection closed") {
    Fixture fixture;
    open(&fixture);
    // A connection of the test's own sends the request and stays open while the response waits.
    struct Client {
        Fixture* fixture;
        PrNetStream* PR_NULLABLE stream;
    };
    Client client{&fixture, nullptr};
    prNetPostBlocking(fixture.net, [](void* PR_NULLABLE context) {
        Client* c = static_cast<Client*>(context);
        PrNetConnectDesc desc{.host = "127.0.0.1", .port = c->fixture->port};
        REQUIRE(prNetConnect(c->fixture->net, &desc, &c->stream) == PrStatus_Ok);
        prNetStreamWrite(c->stream, prStringBytes("GET /later HTTP/1.1\r\n\r\n"));
    }, &client);
    size_t held = 0;
    for (uint32_t i = 0; i < 2000 && held == 0; ++i) {
        prThreadSleep(1);
        struct Count {
            Fixture* fixture;
            size_t* held;
        };
        Count count{&fixture, &held};
        prNetPostBlocking(fixture.net, [](void* PR_NULLABLE context) {
            Count* c = static_cast<Count*>(context);
            *c->held = c->fixture->held.count();
        }, &count);
    }
    REQUIRE(held == 1);
    CHECK(fixture.closed == 0);
    prNetPostBlocking(fixture.net, [](void* PR_NULLABLE context) {
        Client* c = static_cast<Client*>(context);
        prHttpServerDestroy(c->fixture->server);
        c->fixture->server = nullptr;
        prNetStreamDestroy(c->stream);
    }, &client);
    CHECK(fixture.closed == 1);
    CHECK(fixture.held.isEmpty());
    reset(&fixture);
}
