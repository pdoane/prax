#include "pr/array.h"
#include "pr/function.h"
#include "pr/http.h"
#include "pr/http_select.h"
#include "pr/json.h"
#include "pr/mcp.h"
#include "pr/mcp_client.h"
#include "pr/mcp_http.h"
#include "pr/net_sockets.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/thread.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestMcpCApi(void);

namespace pr_impl {

using namespace pr;

namespace {

// The tools of the test's server: echo, which returns its text, progress, which reports half of its work, wait, which
// waits until the test completes it or the client cancels it, and fail.
struct Tools {
    PrMcpCall* PR_NULLABLE waiting = nullptr;
    uint32_t cancelled = 0;
};

void listTools(void* PR_NULLABLE, PrJsonWriter* tools) {
    const PrStringView names[] = {"echo", "progress", "wait", "fail"};
    for (PrStringView name : names) {
        prJsonWriterBeginObject(tools);
        prJsonWriterKey(tools, "name");
        prJsonWriterString(tools, name);
        prJsonWriterKey(tools, "inputSchema");
        prJsonWriterRaw(tools, R"({"type":"object","properties":{"text":{"type":"string"}}})");
        prJsonWriterEndObject(tools);
    }
}

PrStringView textOf(PrMcpCall* call) {
    PrJsonValueIndex object = kPrJsonMissing;
    const PrJson* arguments = prMcpCallArguments(call, &object);
    if (arguments == nullptr)
        return "";
    PrJsonValueIndex text = prJsonMember(arguments, object, "text");
    return text != kPrJsonMissing ? prJsonString(arguments, text) : PrStringView("");
}

void callTool(void* PR_NULLABLE context, PrMcpCall* call) {
    Tools* tools = static_cast<Tools*>(context);
    PrStringView tool = prMcpCallTool(call);
    if (tool == "echo") {
        String structured = concat(R"({"echoed":")", textOf(call), R"("})");
        prMcpCallStructured(call, structured);
    } else if (tool == "progress") {
        prMcpCallProgress(call, 1, 2, "half");
        prMcpCallText(call, "done");
    } else if (tool == "wait") {
        tools->waiting = call;
        prMcpCallDefer(call, [](void* PR_NULLABLE context, PrMcpCall*) {
            Tools* t = static_cast<Tools*>(context);
            ++t->cancelled;
            t->waiting = nullptr;
        }, tools);
    } else if (tool == "fail") {
        prMcpCallFail(call, "it failed");
    } else {
        prMcpCallReject(call, "no such tool");
    }
}

// A server on the loopback, its endpoint, and a client of lib/http that posts to it.
struct Fixture {
    PrNet* net = nullptr;
    Tools tools;
    PrMcpServer* PR_NULLABLE server = nullptr;
    PrMcpHttp* PR_NULLABLE endpoint = nullptr;
    PrHttp* PR_NULLABLE client = nullptr;
    uint16_t port = 0;
    String token;
};

// Runs `fn` on the loop and waits for it.
void onLoop(Fixture& f, const Function<void()>& fn) {
    prNetPostBlocking(f.net, [](void* PR_NULLABLE context) { (*static_cast<const Function<void()>*>(context))(); },
        const_cast<Function<void()>*>(&fn));
}

void open(Fixture& f, PrStringView token = "") {
    f.net = prNetSocketsCreate(manualClock());
    f.token = token;
    onLoop(f, [&] {
        PrMcpServerDesc desc{
            .name = "test",
            .version = "1.0",
            .instructions = "Call echo.",
            .listTools = listTools,
            .callTool = callTool,
            .context = &f.tools,
        };
        f.server = prMcpServerCreate(&desc);
        PrMcpHttpDesc http{.server = f.server, .net = f.net, .host = "127.0.0.1", .path = "/mcp", .token = f.token};
        REQUIRE(prMcpHttpCreate(&http, &f.endpoint) == PrStatus_Ok);
        f.port = prMcpHttpPort(f.endpoint);
        PrHttpDesc client{.net = f.net};
        f.client = prHttpCreate(PrHttpBackend_Default, &client);
    });
}

void reset(Fixture& f) {
    onLoop(f, [&] {
        prMcpHttpDestroy(f.endpoint);
        prMcpServerDestroy(f.server);
        prHttpDestroy(f.client);
    });
    prNetDestroy(f.net);
}

// Waits until `done`, which runs on the loop, returns true.
void until(Fixture& f, const Function<bool()>& done) {
    bool met = false;
    for (uint32_t i = 0; i < 5000 && !met; ++i) {
        onLoop(f, [&] { met = done(); });
        if (!met)
            prThreadSleep(1);
    }
    REQUIRE(met);
}

struct Header {
    String name;
    String value;
};

// A request that a test posts, and what came back, which the loop writes.
struct Post {
    String method = "POST";
    String path = "/mcp";
    String body;
    Array<Header> headers;
    PrHttpExchange* PR_NULLABLE exchange = nullptr;
    uint16_t status = 0;
    String type;
    String received;
    bool ended = false;
};

void postEvent(void* PR_NULLABLE context, PrHttpExchange* exchange, PrHttpEvent event) {
    Post* post = static_cast<Post*>(context);
    if (event == PrHttpEvent_Response) {
        post->status = prHttpExchangeStatus(exchange);
        for (uint32_t i = 0; i < prHttpExchangeHeaderCount(exchange); ++i) {
            PrHttpHeader header = prHttpExchangeHeader(exchange, i);
            if (prAsciiEqualsFold(header.name, "Content-Type"))
                post->type = header.value;
        }
    }
    uint8_t chunk[4096];
    for (size_t got; (got = prHttpExchangeRead(exchange, chunk, sizeof(chunk))) != 0;)
        post->received.append(PrStringView{reinterpret_cast<const char*>(chunk), got});
    if (event == PrHttpEvent_End || event == PrHttpEvent_Fail) {
        post->ended = true;
        prHttpExchangeDestroy(exchange);
        post->exchange = nullptr;
    }
}

// Starts posting `post` to the fixture's endpoint.
void start(Fixture& f, Post& post) {
    onLoop(f, [&] {
        Array<PrHttpHeader> headers;
        for (const Header& header : post.headers)
            headers.push(PrHttpHeader{header.name, header.value});
        String url = format("http://127.0.0.1:{}{}", f.port, post.path);
        PrHttpRequestDesc desc{
            .method = post.method,
            .url = url,
            .headers = headers.data(),
            .headerCount = headers.count(),
            .body = prStringBytes(post.body),
            .event = postEvent,
            .context = &post,
        };
        REQUIRE(prHttpExchangeCreate(f.client, &desc, &post.exchange) == PrStatus_Ok);
    });
}

// Posts `post` and waits for its response to end.
void send(Fixture& f, Post& post) {
    start(f, post);
    until(f, [&] { return post.ended; });
}

constexpr PrStringView kMeta =
    R"("_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}})";

// A request of the stateless revision, with its header fields. `params` holds members of the params, ending in a comma,
// before `_meta`.
Post modern(PrStringView method, PrStringView params = "", PrStringView name = "") {
    Post post;
    post.body = concat(R"({"jsonrpc":"2.0","id":7,"method":")", method, R"(","params":{)", params, kMeta, "}}");
    post.headers.push(Header{"Content-Type", "application/json"});
    post.headers.push(Header{"Accept", "application/json, text/event-stream"});
    post.headers.push(Header{"MCP-Protocol-Version", "2026-07-28"});
    post.headers.push(Header{"Mcp-Method", method});
    if (!name.isEmpty())
        post.headers.push(Header{"Mcp-Name", name});
    return post;
}

// A request of a legacy revision.
Post legacy(PrStringView body) {
    Post post;
    post.body = body;
    post.headers.push(Header{"Content-Type", "application/json"});
    post.headers.push(Header{"Accept", "application/json, text/event-stream"});
    return post;
}

// A message that a client of pr/mcp_client.h sent, and what came back: the messages before its response, in order, and
// its outcome.
struct Exchange {
    PrMcpClientSend* PR_NULLABLE send = nullptr;
    Array<String> received;
    bool done = false;
    PrStatus status = PrStatus_Ok;
    String text;
};

// Creates a client of the fixture's endpoint, on the loop.
PrMcpClient* clientOf(Fixture& f, PrStringView token = "") {
    PrMcpClient* client = nullptr;
    onLoop(f, [&] {
        String url = format("http://127.0.0.1:{}/mcp", f.port);
        PrMcpClientDesc desc{.http = f.client, .url = url, .token = token};
        client = prMcpClientCreate(&desc);
    });
    return client;
}

// Starts sending `message` with `client`.
void begin(Fixture& f, PrMcpClient* client, PrStringView message, Exchange& exchange) {
    onLoop(f, [&] {
        PrMcpClientSendDesc desc{
            .message = message,
            .received = [](void* PR_NULLABLE context, PrStringView text) {
                static_cast<Exchange*>(context)->received.push(String(text));
            },
            .done = [](void* PR_NULLABLE context, PrStatus status, PrStringView text) {
                Exchange* e = static_cast<Exchange*>(context);
                e->done = true;
                e->status = status;
                e->text = text;
                e->send = nullptr;
            },
            .context = &exchange,
        };
        REQUIRE(prMcpClientSend(client, &desc, &exchange.send) == PrStatus_Ok);
    });
}

// Sends `message` with `client` and waits for its outcome.
void exchangeOf(Fixture& f, PrMcpClient* client, PrStringView message, Exchange& exchange) {
    begin(f, client, message, exchange);
    until(f, [&] { return exchange.done; });
}

// Returns a request of the stateless revision.
String requestOf(uint64_t id, PrStringView method, PrStringView params = "") {
    PrJsonWriter* writer = prJsonWriterCreate();
    prMcpClientWriteRequest(writer, id, method, params);
    String text(prJsonWriterText(writer));
    prJsonWriterDestroy(writer);
    return text;
}

bool has(const String& text, PrStringView part) {
    return prStringFind(text, part) < text.count();
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("mcp: the public headers compile as C") {
    CHECK(prTestMcpCApi() == 0);
}

TEST_CASE("mcp: a stateless client discovers the server, lists its tools and calls them") {
    Fixture f;
    open(f);
    Post discover = modern("server/discover");
    send(f, discover);
    CHECK(discover.status == 200);
    CHECK(discover.type == "application/json");
    CHECK(prStringFind(discover.received,
        R"("supportedVersions":["2026-07-28","2025-11-25","2025-06-18","2025-03-26"])") < discover.received.count());
    CHECK(prStringFind(discover.received, R"("tools":{"listChanged":true})") < discover.received.count());
    CHECK(prStringFind(discover.received, R"("instructions":"Call echo.")") < discover.received.count());

    Post list = modern("tools/list");
    send(f, list);
    CHECK(list.status == 200);
    CHECK(prStringFind(list.received, R"("resultType":"complete")") < list.received.count());
    CHECK(prStringFind(list.received, R"({"name":"echo","inputSchema":)") < list.received.count());

    Post echo = modern("tools/call", R"("name":"echo","arguments":{"text":"hi"},)", "echo");
    send(f, echo);
    CHECK(echo.status == 200);
    CHECK(prStringFind(echo.received, R"("content":[{"type":"text","text":"{\"echoed\":\"hi\"}"}])") <
        echo.received.count());
    CHECK(prStringFind(echo.received, R"("structuredContent":{"echoed":"hi"},"isError":false)") <
        echo.received.count());

    Post fail = modern("tools/call", R"("name":"fail",)", "fail");
    send(f, fail);
    CHECK(prStringFind(fail.received, R"("content":[{"type":"text","text":"it failed"}],"isError":true)") <
        fail.received.count());

    Post unknown = modern("tools/call", R"("name":"nothing",)", "nothing");
    send(f, unknown);
    CHECK(prStringFind(unknown.received, R"("error":{"code":-32602,"message":"no such tool"})") <
        unknown.received.count());
    reset(f);
}

TEST_CASE("mcp: a stateless request whose header fields or version do not fit is refused") {
    Fixture f;
    open(f);
    Post mismatch = modern("tools/call", R"("name":"echo",)", "fail");
    send(f, mismatch);
    CHECK(mismatch.status == 400);
    CHECK(prStringFind(mismatch.received, R"("code":-32020)") < mismatch.received.count());

    Post encoded = modern("tools/call", R"("name":"echo",)", "=?base64?ZWNobw==?=");
    send(f, encoded);
    CHECK(encoded.status == 200);

    Post version = modern("tools/list");
    version.body.replace(uint32_t(prStringFind(version.body, "2026-07-28")), 10, "1900-01-01");
    send(f, version);
    CHECK(version.status == 400);
    CHECK(prStringFind(version.received, R"("code":-32022)") < version.received.count());
    CHECK(prStringFind(version.received, R"("requested":"1900-01-01")") < version.received.count());

    Post missing = modern("nothing/here");
    send(f, missing);
    CHECK(missing.status == 404);
    CHECK(prStringFind(missing.received, R"("code":-32601)") < missing.received.count());
    reset(f);
}

TEST_CASE("mcp: a legacy client initializes, lists and calls with no session, and its notifications are accepted") {
    Fixture f;
    open(f);
    Post initialize = legacy(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18",)"
        R"("capabilities":{},"clientInfo":{"name":"c","version":"1"}}})");
    send(f, initialize);
    CHECK(initialize.status == 200);
    CHECK(prStringFind(initialize.received, R"("protocolVersion":"2025-06-18")") < initialize.received.count());
    CHECK(prStringFind(initialize.received, R"("serverInfo":{"name":"test","version":"1.0"})") <
        initialize.received.count());

    Post initialized = legacy(R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
    send(f, initialized);
    CHECK(initialized.status == 202);
    CHECK(initialized.received.isEmpty());

    Post call = legacy(R"({"jsonrpc":"2.0","id":"two","method":"tools/call","params":{"name":"echo",)"
        R"("arguments":{"text":"yo"}}})");
    call.headers.push(Header{"MCP-Protocol-Version", "2025-06-18"});
    send(f, call);
    CHECK(prStringFind(call.received, R"({"jsonrpc":"2.0","id":"two","result":{"content":)") < call.received.count());
    CHECK(prStringFind(call.received, "resultType") == call.received.count());

    Post stream = legacy("");
    stream.method = "GET";
    send(f, stream);
    CHECK(stream.status == 405);
    reset(f);
}

TEST_CASE("mcp: the endpoint refuses other paths, foreign origins, and requests without its token") {
    Fixture f;
    open(f, "secret");
    Post path = modern("tools/list");
    path.path = "/other";
    path.headers.push(Header{"Authorization", "Bearer secret"});
    send(f, path);
    CHECK(path.status == 404);

    Post origin = modern("tools/list");
    origin.headers.push(Header{"Authorization", "Bearer secret"});
    origin.headers.push(Header{"Origin", "https://example.com"});
    send(f, origin);
    CHECK(origin.status == 403);

    Post local = modern("tools/list");
    local.headers.push(Header{"Authorization", "Bearer secret"});
    local.headers.push(Header{"Origin", "http://localhost:8080"});
    send(f, local);
    CHECK(local.status == 200);

    Post anonymous = modern("tools/list");
    send(f, anonymous);
    CHECK(anonymous.status == 401);
    reset(f);
}

TEST_CASE("mcp: progress streams before the result, and a listener hears that the tools changed") {
    Fixture f;
    open(f);
    Post progress = modern("tools/call", R"("name":"progress",)", "progress");
    progress.body.replace(uint32_t(prStringFind(progress.body, R"("_meta":{)")), 9, R"("_meta":{"progressToken":"p1",)");
    send(f, progress);
    CHECK(progress.status == 200);
    CHECK(progress.type == "text/event-stream");
    size_t note = prStringFind(progress.received,
        R"(data: {"jsonrpc":"2.0","method":"notifications/progress","params":{"progressToken":"p1","progress":1,)"
        R"("total":2,"message":"half"}})");
    size_t result = prStringFind(progress.received, R"("content":[{"type":"text","text":"done"}])");
    CHECK(note < result);
    CHECK(result < progress.received.count());

    Post listen = modern("subscriptions/listen", R"("notifications":{"toolsListChanged":true},)");
    start(f, listen);
    until(f, [&] { return prStringFind(listen.received, "notifications/subscriptions/acknowledged") <
        listen.received.count(); });
    CHECK(listen.type == "text/event-stream");
    CHECK(prStringFind(listen.received, R"("io.modelcontextprotocol/subscriptionId":7)") < listen.received.count());
    onLoop(f, [&] { prMcpServerToolsChanged(f.server); });
    until(f, [&] { return prStringFind(listen.received, "notifications/tools/list_changed") < listen.received.count(); });
    // Destroying the endpoint ends the stream.
    onLoop(f, [&] {
        prMcpHttpDestroy(f.endpoint);
        f.endpoint = nullptr;
    });
    until(f, [&] { return listen.ended; });
    reset(f);
}

TEST_CASE("mcp: a deferred call completes later, and closing its request cancels it") {
    Fixture f;
    open(f);
    Post first = modern("tools/call", R"("name":"wait",)", "wait");
    start(f, first);
    until(f, [&] { return f.tools.waiting != nullptr; });
    onLoop(f, [&] {
        prMcpCallText(f.tools.waiting, "finally");
        prMcpCallComplete(f.tools.waiting);
        f.tools.waiting = nullptr;
    });
    until(f, [&] { return first.ended; });
    CHECK(prStringFind(first.received, "finally") < first.received.count());

    Post second = modern("tools/call", R"("name":"wait",)", "wait");
    start(f, second);
    until(f, [&] { return f.tools.waiting != nullptr; });
    onLoop(f, [&] {
        prHttpExchangeDestroy(second.exchange);
        second.exchange = nullptr;
    });
    until(f, [&] { return f.tools.cancelled == 1; });
    CHECK(f.tools.waiting == nullptr);
    reset(f);
}

TEST_CASE("mcp: a client lists and calls tools, with the header fields that its messages need") {
    Fixture f;
    open(f, "secret");
    PrMcpClient* client = clientOf(f, "secret");
    String list = requestOf(1, "tools/list");
    CHECK(has(list, R"("_meta":{"io.modelcontextprotocol/protocolVersion":")" PR_MCP_PROTOCOL_VERSION));
    Exchange listed;
    exchangeOf(f, client, list, listed);
    CHECK(listed.status == PrStatus_Ok);
    CHECK(has(listed.text, R"("id":1,"result":{)"));
    CHECK(has(listed.text, R"("tools":[{"name":"echo")"));

    // A name that is not plain text goes in its header field encoded.
    Exchange echoed;
    exchangeOf(f, client, requestOf(2, "tools/call", R"({"name":"echo","arguments":{"text":"hi"}})"), echoed);
    CHECK(echoed.status == PrStatus_Ok);
    CHECK(has(echoed.text, R"("structuredContent":{"echoed":"hi"})"));
    Exchange rejected;
    exchangeOf(f, client, requestOf(3, "tools/call", R"({"name":"ëcho"})"), rejected);
    CHECK(rejected.status == PrStatus_Ok);
    CHECK(has(rejected.text, "no such tool"));

    Exchange refused;
    PrMcpClient* stranger = clientOf(f, "wrong");
    exchangeOf(f, stranger, list, refused);
    CHECK(refused.status == PrStatus_NotAllowed);
    Exchange malformed;
    onLoop(f, [&] {
        PrMcpClientSendDesc desc{.message = "[1]", .done = [](void* PR_NULLABLE, PrStatus, PrStringView) {}};
        CHECK(prMcpClientSend(client, &desc, &malformed.send) == PrStatus_InvalidData);
        CHECK(malformed.send == nullptr);
        prMcpClientDestroy(stranger);
        prMcpClientDestroy(client);
    });
    reset(f);
}

TEST_CASE("mcp: a client takes the messages of a stream before its response, and a notification's empty answer") {
    Fixture f;
    open(f);
    PrMcpClient* client = clientOf(f);
    Exchange progress;
    exchangeOf(f, client, requestOf(1, "tools/call", R"({"name":"progress","_meta":{"progressToken":"p"}})"), progress);
    CHECK(progress.status == PrStatus_Ok);
    REQUIRE(progress.received.count() == 1);
    CHECK(has(progress.received[0], "notifications/progress"));
    CHECK(has(progress.text, R"("text":"done")"));
    Exchange notified;
    exchangeOf(f, client, R"({"jsonrpc":"2.0","method":"notifications/initialized"})", notified);
    CHECK(notified.status == PrStatus_Ok);
    CHECK(notified.text.isEmpty());
    onLoop(f, [&] { prMcpClientDestroy(client); });
    reset(f);
}

TEST_CASE("mcp: a client forwards a legacy client's messages with the version that its initialize agreed on") {
    Fixture f;
    open(f);
    PrMcpClient* client = clientOf(f);
    Exchange initialized;
    exchangeOf(f, client, R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18",)"
        R"("capabilities":{},"clientInfo":{"name":"c","version":"1"}}})", initialized);
    CHECK(has(initialized.text, R"("protocolVersion":"2025-06-18")"));
    // The call carries no version of its own, so only the header tells the server that it is legacy.
    Exchange called;
    exchangeOf(f, client, R"({"jsonrpc":"2.0","id":"two","method":"tools/call","params":{"name":"echo",)"
        R"("arguments":{"text":"yo"}}})", called);
    CHECK(has(called.text, R"({"jsonrpc":"2.0","id":"two","result":{"content":)"));
    CHECK(!has(called.text, "resultType"));
    onLoop(f, [&] { prMcpClientDestroy(client); });
    reset(f);
}

TEST_CASE("mcp: a client that abandons a call cancels it, and calls nothing more") {
    Fixture f;
    open(f);
    PrMcpClient* client = clientOf(f);
    Exchange waiting;
    begin(f, client, requestOf(1, "tools/call", R"({"name":"wait"})"), waiting);
    until(f, [&] { return f.tools.waiting != nullptr; });
    onLoop(f, [&] { prMcpClientCancel(waiting.send); });
    until(f, [&] { return f.tools.cancelled == 1; });
    CHECK(!waiting.done);
    onLoop(f, [&] { prMcpClientDestroy(client); });
    reset(f);
}
