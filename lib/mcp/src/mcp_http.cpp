// MCP's Streamable HTTP transport (pr/mcp_http.h): an endpoint of an HTTP server, whose exchanges are the sinks of the
// messages that clients post (mcp/src/mcp.h).

#include "pr/mcp_http.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/http_server.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"

#include "mcp/src/mcp.h"

// C opaque types, which the endpoint's own type extends.
struct PrMcpHttp {};

namespace pr_impl {

namespace {

struct Endpoint;

// The exchange of a message that a client posted, until its answer ends. `streaming` is true once its response began a
// stream of server-sent events.
struct HttpSink : McpSink {
    Endpoint* endpoint;
    PrHttpServerExchange* exchange;
    bool streaming;
};

struct Endpoint : PrMcpHttp {
    PrMcpServer* server;
    PrHttpServer* PR_NULLABLE http;
    PrRawString path;
    PrRawString token;
    RawArray<HttpSink*> sinks;
};

const PrHttpHeader kJsonType{"Content-Type", "application/json"};

// Frees a sink whose exchange ended or closed.
void freeSink(HttpSink* sink) {
    sink->endpoint->sinks.removeFirst(sink);
    prMemoryFree(sink);
}

void acceptSink(McpSink* base) {
    HttpSink* sink = static_cast<HttpSink*>(base);
    prHttpServerRespond(sink->exchange, 202, nullptr, 0, PrByteView{});
    freeSink(sink);
}

// Writes `json` as one event of the sink's stream.
void writeEvent(HttpSink* sink, PrStringView json) {
    PrRawString event = prRawStringCopy("event: message\ndata: ");
    prRawStringAppend(&event, json);
    prRawStringAppend(&event, "\n\n");
    PrStringView text = prRawStringView(&event);
    prHttpServerWrite(sink->exchange, PrByteView{reinterpret_cast<const uint8_t*>(text.data), text.size});
    prRawStringReset(&event);
}

void notifySink(McpSink* base, PrStringView json) {
    HttpSink* sink = static_cast<HttpSink*>(base);
    if (!sink->streaming) {
        // A proxy that buffers would hold the events back until the stream ends.
        const PrHttpHeader headers[] = {
            {"Content-Type", "text/event-stream"},
            {"Cache-Control", "no-cache"},
            {"X-Accel-Buffering", "no"},
        };
        prHttpServerBegin(sink->exchange, 200, headers, 3);
        sink->streaming = true;
    }
    writeEvent(sink, json);
}

void respondSink(McpSink* base, uint16_t status, PrStringView json) {
    HttpSink* sink = static_cast<HttpSink*>(base);
    if (sink->streaming) {
        writeEvent(sink, json);
        prHttpServerEnd(sink->exchange);
    } else {
        prHttpServerRespond(sink->exchange, status, &kJsonType, 1,
            PrByteView{reinterpret_cast<const uint8_t*>(json.data), json.size});
    }
    freeSink(sink);
}

// Answers a request that the transport refuses before the server reads it, with `status` and a JSON-RPC error.
void refuse(PrHttpServerExchange* exchange, uint16_t status, PrStringView message, const PrHttpHeader* PR_NULLABLE extra,
        uint32_t extraCount) {
    PrJsonWriter* writer = prJsonWriterCreate();
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "jsonrpc");
    prJsonWriterString(writer, "2.0");
    prJsonWriterKey(writer, "id");
    prJsonWriterNull(writer);
    prJsonWriterKey(writer, "error");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "code");
    prJsonWriterNumber(writer, -32600);
    prJsonWriterKey(writer, "message");
    prJsonWriterString(writer, message);
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
    PrHttpHeader headers[3] = {kJsonType};
    uint32_t count = 1;
    for (uint32_t i = 0; i < extraCount && count < 3; ++i)
        headers[count++] = extra[i];
    PrStringView text = prJsonWriterText(writer);
    prHttpServerRespond(exchange, status, headers, count, PrByteView{
        reinterpret_cast<const uint8_t*>(text.data),
        text.size,
    });
    prJsonWriterDestroy(writer);
}

// Returns true if `origin`, the serialized origin of the page that sent a request, is of the local machine: the
// loopback's addresses, or localhost, at any port.
bool isLocalOrigin(PrStringView origin) {
    size_t scheme = 0;
    if (prStringStartsWith(origin, "http://"))
        scheme = 7;
    else if (prStringStartsWith(origin, "https://"))
        scheme = 8;
    else
        return false;
    PrStringView host = prStringSlice(origin, scheme, origin.size - scheme);
    if (prStringStartsWith(host, "[::1]"))
        return host.size == 5 || host.data[5] == ':';
    size_t colon = prStringFindByte(host, ':');
    PrStringView name = prStringSlice(host, 0, colon);
    return prAsciiEqualsFold(name, "localhost") || name == "127.0.0.1";
}

void onRequest(void* PR_NULLABLE context, PrHttpServerExchange* exchange) {
    Endpoint* endpoint = static_cast<Endpoint*>(context);
    PrStringView target = prHttpServerExchangeTarget(exchange);
    if (prStringSlice(target, 0, prStringFindByte(target, '?')) != prRawStringView(&endpoint->path)) {
        refuse(exchange, 404, "The MCP endpoint is not at this path.", nullptr, 0);
        return;
    }
    // A page in a browser may reach the loopback, and the Origin that the browser sends says whose page it is.
    PrStringView origin = prHttpServerExchangeHeaderValue(exchange, "Origin");
    if (origin.data != nullptr && !isLocalOrigin(origin)) {
        refuse(exchange, 403, "The request's origin may not use this endpoint.", nullptr, 0);
        return;
    }
    if (!prRawStringIsEmpty(&endpoint->token)) {
        PrStringView authorization = prHttpServerExchangeHeaderValue(exchange, "Authorization");
        PrStringView token = prRawStringView(&endpoint->token);
        bool presented = prStringStartsWith(authorization, "Bearer ") &&
            prStringSlice(authorization, 7, authorization.size - 7) == token;
        if (!presented) {
            const PrHttpHeader challenge{"WWW-Authenticate", "Bearer"};
            refuse(exchange, 401, "The request does not present the endpoint's token.", &challenge, 1);
            return;
        }
    }
    if (prHttpServerExchangeMethod(exchange) != "POST") {
        const PrHttpHeader allow{"Allow", "POST"};
        refuse(exchange, 405, "The endpoint takes messages by POST, and keeps no stream or session.", &allow, 1);
        return;
    }
    HttpSink* sink = allocZeroed<HttpSink>();
    sink->acceptFn = acceptSink;
    sink->notifyFn = notifySink;
    sink->respondFn = respondSink;
    sink->endpoint = endpoint;
    sink->exchange = exchange;
    endpoint->sinks.push(sink);
    McpHeaders headers{
        .protocolVersion = prHttpServerExchangeHeaderValue(exchange, "MCP-Protocol-Version"),
        .method = prHttpServerExchangeHeaderValue(exchange, "Mcp-Method"),
        .name = prHttpServerExchangeHeaderValue(exchange, "Mcp-Name"),
        .http = true,
    };
    PrByteView content = prHttpServerExchangeContent(exchange);
    mcpServerReceive(endpoint->server, PrStringView{reinterpret_cast<const char*>(content.data), content.size}, headers, sink);
}

// A client that closes the stream of its request cancels what the request waits for.
void onClosed(void* PR_NULLABLE context, PrHttpServerExchange* exchange) {
    Endpoint* endpoint = static_cast<Endpoint*>(context);
    for (HttpSink* sink : endpoint->sinks) {
        if (sink->exchange == exchange) {
            mcpServerDrop(endpoint->server, sink);
            freeSink(sink);
            return;
        }
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStatus prMcpHttpCreate(const PrMcpHttpDesc* desc, PrMcpHttp* PR_NULLABLE* PR_NONNULL out) {
    PR_ASSERT(prStringStartsWith(desc->path, "/"));
    *out = nullptr;
    Endpoint* endpoint = allocZeroed<Endpoint>();
    endpoint->server = desc->server;
    endpoint->path = prRawStringCopy(desc->path);
    endpoint->token = prRawStringCopy(desc->token);
    PrHttpServerDesc http{
        .net = desc->net,
        .host = desc->host,
        .port = desc->port,
        .request = onRequest,
        .closed = onClosed,
        .context = endpoint,
    };
    PrStatus status = prHttpServerCreate(&http, &endpoint->http);
    if (status != PrStatus_Ok) {
        prRawStringReset(&endpoint->path);
        prRawStringReset(&endpoint->token);
        prMemoryFree(endpoint);
        return status;
    }
    *out = endpoint;
    return PrStatus_Ok;
}

void prMcpHttpDestroy(PrMcpHttp* PR_NULLABLE http) {
    if (http == nullptr)
        return;
    Endpoint* endpoint = static_cast<Endpoint*>(http);
    // Each listening stream is given its result, and each call that waits is cancelled. The server then closes the
    // connections at once, which may cut a stream short of its result.
    while (endpoint->sinks.count != 0) {
        HttpSink* sink = endpoint->sinks.data[endpoint->sinks.count - 1];
        mcpServerClose(endpoint->server, sink);
        if (endpoint->sinks.count != 0 && endpoint->sinks.data[endpoint->sinks.count - 1] == sink)
            freeSink(sink);
    }
    prHttpServerDestroy(endpoint->http);
    endpoint->sinks.reset();
    prRawStringReset(&endpoint->path);
    prRawStringReset(&endpoint->token);
    prMemoryFree(endpoint);
}

uint16_t prMcpHttpPort(const PrMcpHttp* http) {
    return prHttpServerPort(static_cast<const Endpoint*>(http)->http);
}
