// The Model Context Protocol: a server of tools, over the messages that its transports hand it (mcp/src/mcp.h).

#include "pr/mcp.h"
#include "mcp/src/mcp.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/base64.h"
#include "pr/count_of.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"

// C opaque types, which the server's own types extend.
struct PrMcpServer {};
struct PrMcpCall {};

namespace pr_impl {

namespace {

// The revisions that a server serves: the stateless ones, and the ones that open with `initialize`, newest first.
constexpr PrStringView kModernVersions[] = {PR_MCP_PROTOCOL_VERSION};
constexpr PrStringView kLegacyVersions[] = {PR_MCP_PROTOCOL_VERSION_LEGACY, "2025-06-18", "2025-03-26"};

// The keys of a request's `_meta` in the stateless revision.
constexpr PrStringView kMetaVersion = "io.modelcontextprotocol/protocolVersion";
constexpr PrStringView kMetaCapabilities = "io.modelcontextprotocol/clientCapabilities";
constexpr PrStringView kMetaServerInfo = "io.modelcontextprotocol/serverInfo";
constexpr PrStringView kMetaSubscription = "io.modelcontextprotocol/subscriptionId";

// JSON-RPC's error codes, and MCP's.
enum : int32_t {
    ErrorCode_Parse = -32700,
    ErrorCode_InvalidRequest = -32600,
    ErrorCode_MethodNotFound = -32601,
    ErrorCode_InvalidParams = -32602,
    ErrorCode_HeaderMismatch = -32020,
    ErrorCode_UnsupportedVersion = -32022,
};
typedef int32_t ErrorCode;

struct Server;

// A call of a tool. `document` holds the request, whose id, arguments and progress token it views.
struct Call : PrMcpCall {
    Server* server;
    McpSink* PR_NULLABLE sink;      // null once the transport lost it
    PrJson* document;
    PrJsonValueIndex id;
    PrJsonValueIndex arguments;     // kPrJsonMissing for none
    PrJsonValueIndex progressToken; // kPrJsonMissing if the client asked for no progress
    PrStringView tool;
    bool modern;
    PrJsonWriter* content;          // the items of the result's content, as an open array
    PrRawString structured;         // the structured content's JSON text, or the null string
    PrRawString rejection;          // the message of a protocol error, or the null string
    bool failed;
    bool running;                   // the call function is on the stack
    bool deferred;
    bool completed;
    PrMcpCancelFn PR_NULLABLE cancel;
    void* PR_NULLABLE cancelContext;
};

// A request that listens for notifications (`subscriptions/listen`) until its transport closes it.
struct Listener {
    McpSink* sink;
    PrRawString id;                 // the JSON text of the request's id, which is the subscription's
    bool tools;                     // it listens for changes of the list of tools
};

struct Server : PrMcpServer {
    PrRawString name;
    PrRawString version;
    PrRawString instructions;
    PrMcpListToolsFn listTools;
    PrMcpCallToolFn callTool;
    void* PR_NULLABLE context;
    RawArray<Call*> calls;          // the deferred calls
    RawArray<Listener> listeners;
};

// The parts of a request that every answer uses.
struct Request {
    const PrJson* document;
    PrJsonValueIndex id;
    PrJsonValueIndex params;        // kPrJsonMissing for none
    PrJsonValueIndex meta;          // the params' `_meta`, or kPrJsonMissing
    PrStringView method;
    bool modern;
};

PrJsonValueIndex member(const PrJson* document, PrJsonValueIndex object, PrStringView key) {
    if (object == kPrJsonMissing || prJsonKind(document, object) != PrJsonKind_Object)
        return kPrJsonMissing;
    return prJsonMember(document, object, key);
}

PrStringView stringOf(const PrJson* document, PrJsonValueIndex index) {
    if (index == kPrJsonMissing || prJsonKind(document, index) != PrJsonKind_String)
        return PrStringView{};
    return prJsonString(document, index);
}

// Returns the JSON text of the value at `index`, which the caller releases.
PrRawString textOf(const PrJson* document, PrJsonValueIndex index) {
    PrJsonWriter* writer = prJsonWriterCreate();
    prJsonWriterValue(writer, document, index);
    PrRawString text = prRawStringCopy(prJsonWriterText(writer));
    prJsonWriterDestroy(writer);
    return text;
}

bool listed(const PrStringView* versions, size_t count, PrStringView version) {
    for (size_t i = 0; i < count; ++i) {
        if (versions[i] == version)
            return true;
    }
    return false;
}

// Begins a response to `request`: its JSON-RPC envelope, up to the value of `result` or `error`, whose key it writes.
void beginResponse(PrJsonWriter* writer, const PrJson* document, PrJsonValueIndex id, PrStringView key) {
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "jsonrpc");
    prJsonWriterString(writer, "2.0");
    prJsonWriterKey(writer, "id");
    if (id == kPrJsonMissing)
        prJsonWriterNull(writer);
    else
        prJsonWriterValue(writer, document, id);
    prJsonWriterKey(writer, key);
}

// Writes the members of a result that the stateless revision adds: its type, and the server that answers.
void writeModernMembers(PrJsonWriter* writer, const Server* server) {
    prJsonWriterKey(writer, "resultType");
    prJsonWriterString(writer, "complete");
    prJsonWriterKey(writer, "_meta");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, kMetaServerInfo);
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "name");
    prJsonWriterString(writer, prRawStringView(&server->name));
    prJsonWriterKey(writer, "version");
    prJsonWriterString(writer, prRawStringView(&server->version));
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
}

// Answers `request` with an error of `code` and `message`, and `data` as JSON text if it is not empty.
void respondError(McpSink* sink, const Request& request, uint16_t status, int32_t code, PrStringView message,
        PrStringView data = {}) {
    PrJsonWriter* writer = prJsonWriterCreate();
    beginResponse(writer, request.document, request.id, "error");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "code");
    prJsonWriterNumber(writer, code);
    prJsonWriterKey(writer, "message");
    prJsonWriterString(writer, message);
    if (data.size != 0) {
        prJsonWriterKey(writer, "data");
        prJsonWriterRaw(writer, data);
    }
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
    sink->respondFn(sink, status, prJsonWriterText(writer));
    prJsonWriterDestroy(writer);
}

// Writes the versions that the server serves, as a JSON array.
void writeVersions(PrJsonWriter* writer) {
    prJsonWriterBeginArray(writer);
    for (PrStringView version : kModernVersions)
        prJsonWriterString(writer, version);
    for (PrStringView version : kLegacyVersions)
        prJsonWriterString(writer, version);
    prJsonWriterEndArray(writer);
}

// Writes the server's name and version as the object of a legacy result's `serverInfo`.
void writeServerInfo(PrJsonWriter* writer, const Server* server) {
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "name");
    prJsonWriterString(writer, prRawStringView(&server->name));
    prJsonWriterKey(writer, "version");
    prJsonWriterString(writer, prRawStringView(&server->version));
    prJsonWriterEndObject(writer);
}

// Answers `server/discover`.
void discover(Server* server, const Request& request, McpSink* sink) {
    PrJsonWriter* writer = prJsonWriterCreate();
    beginResponse(writer, request.document, request.id, "result");
    prJsonWriterBeginObject(writer);
    writeModernMembers(writer, server);
    prJsonWriterKey(writer, "supportedVersions");
    writeVersions(writer);
    prJsonWriterKey(writer, "capabilities");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "tools");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "listChanged");
    prJsonWriterBool(writer, true);
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
    // The tools change as the application runs, so a client asks again rather than keep what it learned.
    prJsonWriterKey(writer, "ttlMs");
    prJsonWriterNumber(writer, 0);
    prJsonWriterKey(writer, "cacheScope");
    prJsonWriterString(writer, "private");
    if (!prRawStringIsEmpty(&server->instructions)) {
        prJsonWriterKey(writer, "instructions");
        prJsonWriterString(writer, prRawStringView(&server->instructions));
    }
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
    sink->respondFn(sink, 200, prJsonWriterText(writer));
    prJsonWriterDestroy(writer);
}

// Answers a legacy client's `initialize` with the revision that it asked for, if the server serves it, or else the
// newest legacy revision. No stream carries a legacy client's notifications, so the list of tools promises none.
void initialize(Server* server, const Request& request, McpSink* sink) {
    PrStringView asked = stringOf(request.document, member(request.document, request.params, "protocolVersion"));
    PrStringView version = listed(kLegacyVersions, countOf(kLegacyVersions), asked) ? asked : kLegacyVersions[0];
    PrJsonWriter* writer = prJsonWriterCreate();
    beginResponse(writer, request.document, request.id, "result");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "protocolVersion");
    prJsonWriterString(writer, version);
    prJsonWriterKey(writer, "capabilities");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "tools");
    prJsonWriterBeginObject(writer);
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
    prJsonWriterKey(writer, "serverInfo");
    writeServerInfo(writer, server);
    if (!prRawStringIsEmpty(&server->instructions)) {
        prJsonWriterKey(writer, "instructions");
        prJsonWriterString(writer, prRawStringView(&server->instructions));
    }
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
    sink->respondFn(sink, 200, prJsonWriterText(writer));
    prJsonWriterDestroy(writer);
}

// Answers a request whose result is empty, apart from the stateless revision's members, as `ping` is.
void respondEmpty(Server* server, const Request& request, McpSink* sink) {
    PrJsonWriter* writer = prJsonWriterCreate();
    beginResponse(writer, request.document, request.id, "result");
    prJsonWriterBeginObject(writer);
    if (request.modern)
        writeModernMembers(writer, server);
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
    sink->respondFn(sink, 200, prJsonWriterText(writer));
    prJsonWriterDestroy(writer);
}

void listTools(Server* server, const Request& request, McpSink* sink) {
    PrJsonWriter* writer = prJsonWriterCreate();
    beginResponse(writer, request.document, request.id, "result");
    prJsonWriterBeginObject(writer);
    if (request.modern) {
        writeModernMembers(writer, server);
        prJsonWriterKey(writer, "ttlMs");
        prJsonWriterNumber(writer, 0);
        prJsonWriterKey(writer, "cacheScope");
        prJsonWriterString(writer, "private");
    }
    prJsonWriterKey(writer, "tools");
    prJsonWriterBeginArray(writer);
    server->listTools(server->context, writer);
    prJsonWriterEndArray(writer);
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
    sink->respondFn(sink, 200, prJsonWriterText(writer));
    prJsonWriterDestroy(writer);
}

void freeCall(Call* call) {
    prJsonDestroy(call->document);
    prJsonWriterDestroy(call->content);
    prRawStringReset(&call->structured);
    prRawStringReset(&call->rejection);
    prMemoryFree(call);
}

// Sends the call's result, or its protocol error, if its sink remains, and frees it.
void finishCall(Call* call) {
    Server* server = call->server;
    if (call->deferred)
        server->calls.removeFirst(call);
    McpSink* sink = call->sink;
    if (sink != nullptr) {
        Request request{.document = call->document, .id = call->id, .modern = call->modern};
        if (!prRawStringIsNull(&call->rejection)) {
            respondError(sink, request, 200, ErrorCode_InvalidParams, prRawStringView(&call->rejection));
        } else {
            prJsonWriterEndArray(call->content);
            PrJsonWriter* writer = prJsonWriterCreate();
            beginResponse(writer, call->document, call->id, "result");
            prJsonWriterBeginObject(writer);
            if (call->modern)
                writeModernMembers(writer, server);
            prJsonWriterKey(writer, "content");
            prJsonWriterRaw(writer, prJsonWriterText(call->content));
            if (!prRawStringIsNull(&call->structured)) {
                prJsonWriterKey(writer, "structuredContent");
                prJsonWriterRaw(writer, prRawStringView(&call->structured));
            }
            prJsonWriterKey(writer, "isError");
            prJsonWriterBool(writer, call->failed);
            prJsonWriterEndObject(writer);
            prJsonWriterEndObject(writer);
            sink->respondFn(sink, 200, prJsonWriterText(writer));
            prJsonWriterDestroy(writer);
        }
    }
    freeCall(call);
}

// Cancels a deferred call: the application stops it, and it is freed with no result.
void cancelCall(Call* call) {
    call->server->calls.removeFirst(call);
    if (call->cancel != nullptr)
        call->cancel(call->cancelContext, call);
    freeCall(call);
}

// Starts a call of `tools/call`, which takes `document`.
void callTool(Server* server, PrJson* document, const Request& request, McpSink* sink) {
    PrJsonValueIndex name = member(document, request.params, "name");
    PrJsonValueIndex arguments = member(document, request.params, "arguments");
    if (stringOf(document, name).size == 0 ||
            (arguments != kPrJsonMissing && prJsonKind(document, arguments) != PrJsonKind_Object)) {
        respondError(sink, request, 200, ErrorCode_InvalidParams, "tools/call takes a tool's name and an object of arguments.");
        prJsonDestroy(document);
        return;
    }
    Call* call = allocZeroed<Call>();
    call->server = server;
    call->sink = sink;
    call->document = document;
    call->id = request.id;
    call->arguments = arguments;
    call->progressToken = member(document, request.meta, "progressToken");
    call->tool = prJsonString(document, name);
    call->modern = request.modern;
    call->content = prJsonWriterCreate();
    prJsonWriterBeginArray(call->content);
    call->running = true;
    server->callTool(server->context, call);
    call->running = false;
    if (call->deferred && !call->completed)
        return;
    finishCall(call);
}

// Starts listening for the notifications that `subscriptions/listen` asks for, and acknowledges them.
void listen(Server* server, const Request& request, McpSink* sink) {
    PrJsonValueIndex filter = member(request.document, request.params, "notifications");
    PrJsonValueIndex tools = member(request.document, filter, "toolsListChanged");
    Listener listener{
        .sink = sink,
        .tools = tools != kPrJsonMissing && prJsonKind(request.document, tools) == PrJsonKind_True,
    };
    listener.id = textOf(request.document, request.id);
    server->listeners.push(listener);
    PrJsonWriter* writer = prJsonWriterCreate();
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "jsonrpc");
    prJsonWriterString(writer, "2.0");
    prJsonWriterKey(writer, "method");
    prJsonWriterString(writer, "notifications/subscriptions/acknowledged");
    prJsonWriterKey(writer, "params");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "_meta");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, kMetaSubscription);
    prJsonWriterRaw(writer, prRawStringView(&listener.id));
    prJsonWriterEndObject(writer);
    prJsonWriterKey(writer, "notifications");
    prJsonWriterBeginObject(writer);
    if (listener.tools) {
        prJsonWriterKey(writer, "toolsListChanged");
        prJsonWriterBool(writer, true);
    }
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
    sink->notifyFn(sink, prJsonWriterText(writer));
    prJsonWriterDestroy(writer);
}

// Returns the value of a header field encoded as MCP encodes a value that is not plain text, `=?base64?...?=`, decoded
// into `out`, or the field itself.
PrStringView decodedHeader(PrStringView value, PrRawString* out) {
    if (!prStringStartsWith(value, "=?base64?") || !prStringEndsWith(value, "?="))
        return value;
    PrStringView encoded = prStringSlice(value, 9, value.size - 11);
    size_t capacity = prBase64DecodedCapacity(encoded.size);
    prRawStringReset(out);
    *out = prRawStringCopy("");
    char* bytes = static_cast<char*>(prMemoryAlloc(capacity + 1));
    size_t size = 0;
    if (prBase64Decode(encoded, bytes, capacity, &size))
        prRawStringAppend(out, PrStringView{bytes, size});
    prMemoryFree(bytes);
    return prRawStringView(out);
}

// Checks a request of the stateless revision: a version that the server serves, the client's capabilities, and, over
// HTTP, header fields that match the body. Answers the request and returns false if it fails.
bool checkModern(const Request& request, PrStringView version, const McpHeaders& headers, McpSink* sink) {
    if (!listed(kModernVersions, countOf(kModernVersions), version)) {
        PrJsonWriter* data = prJsonWriterCreate();
        prJsonWriterBeginObject(data);
        prJsonWriterKey(data, "supported");
        writeVersions(data);
        prJsonWriterKey(data, "requested");
        prJsonWriterString(data, version);
        prJsonWriterEndObject(data);
        respondError(sink, request, 400, ErrorCode_UnsupportedVersion, "Unsupported protocol version",
            prJsonWriterText(data));
        prJsonWriterDestroy(data);
        return false;
    }
    if (member(request.document, request.meta, kMetaCapabilities) == kPrJsonMissing) {
        respondError(sink, request, 400, ErrorCode_InvalidParams,
            "The request's _meta lacks io.modelcontextprotocol/clientCapabilities.");
        return false;
    }
    if (!headers.http)
        return true;
    if (headers.protocolVersion != version) {
        respondError(sink, request, 400, ErrorCode_HeaderMismatch,
            "Header mismatch: MCP-Protocol-Version does not match the request's protocol version.");
        return false;
    }
    if (headers.method != request.method) {
        respondError(sink, request, 400, ErrorCode_HeaderMismatch,
            "Header mismatch: Mcp-Method does not match the request's method.");
        return false;
    }
    if (request.method == "tools/call") {
        PrRawString decoded = prRawStringNull();
        PrStringView name = decodedHeader(headers.name, &decoded);
        bool matches = headers.name.data != nullptr &&
            name == stringOf(request.document, member(request.document, request.params, "name"));
        prRawStringReset(&decoded);
        if (!matches) {
            respondError(sink, request, 400, ErrorCode_HeaderMismatch,
                "Header mismatch: Mcp-Name does not match the name of the tool that the request calls.");
            return false;
        }
    }
    return true;
}

// Handles a notification of the client: the cancellation of a call, which a legacy client sends.
void notified(Server* server, const PrJson* document, PrJsonValueIndex root) {
    PrStringView method = stringOf(document, member(document, root, "method"));
    if (method != "notifications/cancelled")
        return;
    PrJsonValueIndex requestId = member(document, member(document, root, "params"), "requestId");
    if (requestId == kPrJsonMissing)
        return;
    PrRawString wanted = textOf(document, requestId);
    for (uint32_t i = 0; i < server->calls.count; ++i) {
        Call* call = server->calls.data[i];
        PrRawString id = textOf(call->document, call->id);
        bool same = prRawStringView(&id) == prRawStringView(&wanted);
        prRawStringReset(&id);
        if (same) {
            McpSink* sink = call->sink;
            cancelCall(call);
            // The request that the call answered ends with no result, which a cancelled request expects.
            if (sink != nullptr) {
                Request request{.document = document, .id = requestId};
                respondError(sink, request, 200, ErrorCode_InvalidRequest, "The request was cancelled.");
            }
            break;
        }
    }
    prRawStringReset(&wanted);
}

void freeListener(Listener& listener) {
    prRawStringReset(&listener.id);
}

} // namespace

void mcpServerReceive(PrMcpServer* server, PrStringView text, const McpHeaders& headers, McpSink* sink) {
    Server* state = static_cast<Server*>(server);
    PrJson* document = prJsonCreate();
    Request request{.document = document, .id = kPrJsonMissing, .params = kPrJsonMissing, .meta = kPrJsonMissing};
    if (!prJsonParse(document, text, nullptr)) {
        respondError(sink, request, 400, ErrorCode_Parse, "The message is not JSON.");
        prJsonDestroy(document);
        return;
    }
    PrJsonValueIndex root = 0;
    if (prJsonKind(document, root) != PrJsonKind_Object) {
        respondError(sink, request, 400, ErrorCode_InvalidRequest, "A message is one JSON-RPC object.");
        prJsonDestroy(document);
        return;
    }
    request.id = member(document, root, "id");
    PrJsonValueIndex method = member(document, root, "method");
    // A response that the client sends, or a notification, needs no answer.
    if (method == kPrJsonMissing || request.id == kPrJsonMissing) {
        if (method != kPrJsonMissing)
            notified(state, document, root);
        sink->acceptFn(sink);
        prJsonDestroy(document);
        return;
    }
    request.method = stringOf(document, method);
    request.params = member(document, root, "params");
    request.meta = member(document, request.params, "_meta");
    PrStringView version = stringOf(document, member(document, request.meta, kMetaVersion));
    request.modern = version.data != nullptr;
    if (request.modern) {
        if (!checkModern(request, version, headers, sink)) {
            prJsonDestroy(document);
            return;
        }
    } else if (headers.http && request.method != "initialize" && headers.protocolVersion.data != nullptr &&
            !listed(kLegacyVersions, countOf(kLegacyVersions), headers.protocolVersion)) {
        respondError(sink, request, 400, ErrorCode_InvalidRequest, "The MCP-Protocol-Version is not one served.");
        prJsonDestroy(document);
        return;
    }

    if (request.method == "tools/call") {
        callTool(state, document, request, sink);
        return;
    }
    if (request.method == "server/discover") {
        discover(state, request, sink);
    } else if (request.method == "initialize" && !request.modern) {
        initialize(state, request, sink);
    } else if (request.method == "ping") {
        respondEmpty(state, request, sink);
    } else if (request.method == "tools/list") {
        listTools(state, request, sink);
    } else if (request.method == "subscriptions/listen" && request.modern) {
        listen(state, request, sink);
    } else {
        respondError(sink, request, request.modern ? 404 : 200, ErrorCode_MethodNotFound, "The method is not served.");
    }
    prJsonDestroy(document);
}

void mcpServerDrop(PrMcpServer* server, McpSink* sink) {
    Server* state = static_cast<Server*>(server);
    for (uint32_t i = 0; i < state->calls.count; ++i) {
        if (state->calls.data[i]->sink == sink) {
            cancelCall(state->calls.data[i]);
            return;
        }
    }
    for (uint32_t i = 0; i < state->listeners.count; ++i) {
        if (state->listeners.data[i].sink == sink) {
            freeListener(state->listeners.data[i]);
            state->listeners.erase(i);
            return;
        }
    }
}

void mcpServerClose(PrMcpServer* server, McpSink* sink) {
    Server* state = static_cast<Server*>(server);
    for (uint32_t i = 0; i < state->listeners.count; ++i) {
        Listener& listener = state->listeners.data[i];
        if (listener.sink != sink)
            continue;
        // The listening request ends with its result, which names the subscription.
        PrJsonWriter* writer = prJsonWriterCreate();
        prJsonWriterBeginObject(writer);
        prJsonWriterKey(writer, "jsonrpc");
        prJsonWriterString(writer, "2.0");
        prJsonWriterKey(writer, "id");
        prJsonWriterRaw(writer, prRawStringView(&listener.id));
        prJsonWriterKey(writer, "result");
        prJsonWriterBeginObject(writer);
        prJsonWriterKey(writer, "resultType");
        prJsonWriterString(writer, "complete");
        prJsonWriterKey(writer, "_meta");
        prJsonWriterBeginObject(writer);
        prJsonWriterKey(writer, kMetaSubscription);
        prJsonWriterRaw(writer, prRawStringView(&listener.id));
        prJsonWriterEndObject(writer);
        prJsonWriterEndObject(writer);
        prJsonWriterEndObject(writer);
        freeListener(listener);
        state->listeners.erase(i);
        sink->respondFn(sink, 200, prJsonWriterText(writer));
        prJsonWriterDestroy(writer);
        return;
    }
    mcpServerDrop(server, sink);
}

} // namespace pr_impl

using namespace pr_impl;

PrMcpServer* prMcpServerCreate(const PrMcpServerDesc* desc) {
    PR_ASSERT(desc->listTools != nullptr && desc->callTool != nullptr);
    Server* server = allocZeroed<Server>();
    server->name = prRawStringCopy(desc->name);
    server->version = prRawStringCopy(desc->version);
    server->instructions = prRawStringCopy(desc->instructions);
    server->listTools = desc->listTools;
    server->callTool = desc->callTool;
    server->context = desc->context;
    return server;
}

void prMcpServerDestroy(PrMcpServer* PR_NULLABLE server) {
    if (server == nullptr)
        return;
    Server* state = static_cast<Server*>(server);
    PR_ASSERT(state->calls.count == 0 && state->listeners.count == 0);
    state->calls.reset();
    state->listeners.reset();
    prRawStringReset(&state->name);
    prRawStringReset(&state->version);
    prRawStringReset(&state->instructions);
    prMemoryFree(state);
}

void prMcpServerToolsChanged(PrMcpServer* server) {
    Server* state = static_cast<Server*>(server);
    for (const Listener& listener : state->listeners) {
        if (!listener.tools)
            continue;
        PrJsonWriter* writer = prJsonWriterCreate();
        prJsonWriterBeginObject(writer);
        prJsonWriterKey(writer, "jsonrpc");
        prJsonWriterString(writer, "2.0");
        prJsonWriterKey(writer, "method");
        prJsonWriterString(writer, "notifications/tools/list_changed");
        prJsonWriterKey(writer, "params");
        prJsonWriterBeginObject(writer);
        prJsonWriterKey(writer, "_meta");
        prJsonWriterBeginObject(writer);
        prJsonWriterKey(writer, kMetaSubscription);
        prJsonWriterRaw(writer, prRawStringView(&listener.id));
        prJsonWriterEndObject(writer);
        prJsonWriterEndObject(writer);
        prJsonWriterEndObject(writer);
        listener.sink->notifyFn(listener.sink, prJsonWriterText(writer));
        prJsonWriterDestroy(writer);
    }
}

PrStringView prMcpCallTool(const PrMcpCall* call) {
    return static_cast<const Call*>(call)->tool;
}

const PrJson* PR_NULLABLE prMcpCallArguments(const PrMcpCall* call, PrJsonValueIndex* object) {
    const Call* state = static_cast<const Call*>(call);
    *object = state->arguments;
    return state->arguments != kPrJsonMissing ? state->document : nullptr;
}

void prMcpCallText(PrMcpCall* call, PrStringView text) {
    Call* state = static_cast<Call*>(call);
    prJsonWriterBeginObject(state->content);
    prJsonWriterKey(state->content, "type");
    prJsonWriterString(state->content, "text");
    prJsonWriterKey(state->content, "text");
    prJsonWriterString(state->content, text);
    prJsonWriterEndObject(state->content);
}

void prMcpCallImage(PrMcpCall* call, PrByteView bytes, PrStringView mimeType) {
    Call* state = static_cast<Call*>(call);
    size_t size = prBase64EncodedSize(bytes.size);
    char* encoded = static_cast<char*>(prMemoryAlloc(size + 1));
    size_t written = prBase64Encode(PrStringView{reinterpret_cast<const char*>(bytes.data), bytes.size}, encoded, size);
    prJsonWriterBeginObject(state->content);
    prJsonWriterKey(state->content, "type");
    prJsonWriterString(state->content, "image");
    prJsonWriterKey(state->content, "data");
    prJsonWriterString(state->content, PrStringView{encoded, written});
    prJsonWriterKey(state->content, "mimeType");
    prJsonWriterString(state->content, mimeType);
    prJsonWriterEndObject(state->content);
    prMemoryFree(encoded);
}

void prMcpCallStructured(PrMcpCall* call, PrStringView json) {
    Call* state = static_cast<Call*>(call);
    prRawStringReset(&state->structured);
    state->structured = prRawStringCopy(json);
    prMcpCallText(call, json);
}

void prMcpCallFail(PrMcpCall* call, PrStringView message) {
    static_cast<Call*>(call)->failed = true;
    prMcpCallText(call, message);
}

void prMcpCallReject(PrMcpCall* call, PrStringView message) {
    Call* state = static_cast<Call*>(call);
    prRawStringReset(&state->rejection);
    state->rejection = prRawStringCopy(message);
}

void prMcpCallProgress(PrMcpCall* call, double progress, double total, PrStringView message) {
    Call* state = static_cast<Call*>(call);
    if (state->progressToken == kPrJsonMissing || state->sink == nullptr)
        return;
    PrJsonWriter* writer = prJsonWriterCreate();
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "jsonrpc");
    prJsonWriterString(writer, "2.0");
    prJsonWriterKey(writer, "method");
    prJsonWriterString(writer, "notifications/progress");
    prJsonWriterKey(writer, "params");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "progressToken");
    prJsonWriterValue(writer, state->document, state->progressToken);
    prJsonWriterKey(writer, "progress");
    prJsonWriterNumber(writer, progress);
    if (total > 0) {
        prJsonWriterKey(writer, "total");
        prJsonWriterNumber(writer, total);
    }
    if (message.size != 0) {
        prJsonWriterKey(writer, "message");
        prJsonWriterString(writer, message);
    }
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
    state->sink->notifyFn(state->sink, prJsonWriterText(writer));
    prJsonWriterDestroy(writer);
}

void prMcpCallDefer(PrMcpCall* call, PrMcpCancelFn PR_NULLABLE cancel, void* PR_NULLABLE context) {
    Call* state = static_cast<Call*>(call);
    PR_ASSERT(state->running && !state->deferred);
    state->deferred = true;
    state->cancel = cancel;
    state->cancelContext = context;
    state->server->calls.push(state);
}

void prMcpCallComplete(PrMcpCall* call) {
    Call* state = static_cast<Call*>(call);
    PR_ASSERT(state->deferred && !state->completed);
    state->completed = true;
    if (!state->running)
        finishCall(state);
}
