// MCP's client over Streamable HTTP (pr/mcp_client.h): each message is a POST, whose reply is one JSON message or a
// stream of server-sent events.

#include "pr/mcp_client.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/base64.h"
#include "pr/mcp.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"

// C opaque types, which the client's own types extend.
struct PrMcpClient {};
struct PrMcpClientSend {};

namespace pr_impl {

namespace {

struct Client;

// A message on its way: its exchange, the header fields that it carries, and what its reply has brought so far. A reply
// that streams events gathers each event's data in `data` until the event ends, and the response in `response`.
struct Send : PrMcpClientSend {
    Client* client;
    PrHttpExchange* PR_NULLABLE exchange;
    PrRawString body;
    PrRawString version;
    PrRawString method;
    PrRawString name;
    PrMcpClientMessageFn PR_NULLABLE received;
    PrMcpClientDoneFn done;
    void* PR_NULLABLE context;
    bool initializing;              // the message is an initialize request, whose response agrees on a version
    bool streaming;
    uint16_t status;
    PrRawString pending;            // the bytes of the stream after its last complete line
    PrRawString data;               // the data lines of the event so far, or the null string before its first
    PrRawString response;
    PrRawString text;               // the content of a reply that does not stream
};

struct Client : PrMcpClient {
    PrHttp* http;
    PrRawString url;
    PrRawString authorization;      // "Bearer <token>", or the null string
    PrRawString version;            // the version that an initialize response agreed on, or the null string
    RawArray<Send*> sends;
};

// The key of the version in a request's _meta, and of the client's capabilities.
constexpr PrStringView kMetaVersion = "io.modelcontextprotocol/protocolVersion";
constexpr PrStringView kMetaCapabilities = "io.modelcontextprotocol/clientCapabilities";

PrStringView stringAt(const PrJson* document, PrJsonValueIndex index) {
    if (index == kPrJsonMissing || prJsonKind(document, index) != PrJsonKind_String)
        return PrStringView{};
    return prJsonString(document, index);
}

// Returns true if `value` goes in a header field as it is: printable ASCII, without space at either end. Any other
// value goes as MCP encodes it, `=?base64?...?=`.
bool plainHeader(PrStringView value) {
    if (value.size != 0 && (value.data[0] == ' ' || value.data[value.size - 1] == ' '))
        return false;
    for (size_t i = 0; i < value.size; ++i) {
        if (value.data[i] < 0x20 || value.data[i] > 0x7e)
            return false;
    }
    return true;
}

PrRawString headerValue(PrStringView value) {
    if (plainHeader(value))
        return prRawStringCopy(value);
    PrRawString encoded = prRawStringCopy("=?base64?");
    size_t size = prBase64EncodedSize(value.size);
    char* bytes = static_cast<char*>(prMemoryAlloc(size + 1));
    prBase64Encode(value, bytes, size);
    prRawStringAppend(&encoded, PrStringView{bytes, size});
    prMemoryFree(bytes);
    prRawStringAppend(&encoded, "?=");
    return encoded;
}

// Returns true if `message` is a response: it has an id and a result or an error, and no method.
bool isResponse(PrStringView message) {
    PrJson* document = prJsonCreate();
    bool response = false;
    if (prJsonParse(document, message, nullptr) && prJsonKind(document, 0) == PrJsonKind_Object) {
        response = prJsonMember(document, 0, "id") != kPrJsonMissing &&
            prJsonMember(document, 0, "method") == kPrJsonMissing &&
            (prJsonMember(document, 0, "result") != kPrJsonMissing ||
                prJsonMember(document, 0, "error") != kPrJsonMissing);
    }
    prJsonDestroy(document);
    return response;
}

void freeSend(Send* send) {
    send->client->sends.removeFirst(send);
    prHttpExchangeDestroy(send->exchange);
    prRawStringReset(&send->body);
    prRawStringReset(&send->version);
    prRawStringReset(&send->method);
    prRawStringReset(&send->name);
    prRawStringReset(&send->pending);
    prRawStringReset(&send->data);
    prRawStringReset(&send->response);
    prRawStringReset(&send->text);
    prMemoryFree(send);
}

// Remembers the version that an initialize response agreed on.
void noteVersion(Send* send, PrStringView response) {
    PrJson* document = prJsonCreate();
    if (prJsonParse(document, response, nullptr)) {
        PrStringView version = stringAt(document, prJsonMember(document, prJsonMember(document, 0, "result"),
            "protocolVersion"));
        if (version.size != 0) {
            prRawStringReset(&send->client->version);
            send->client->version = prRawStringCopy(version);
        }
    }
    prJsonDestroy(document);
}

// Calls the done function and frees the message.
void finish(Send* send, PrStatus status, PrStringView text) {
    if (status == PrStatus_Ok && send->initializing)
        noteVersion(send, text);
    send->done(send->context, status, text);
    freeSend(send);
}

// Takes an event of the stream: the response, or a message before it.
void dispatchEvent(Send* send) {
    if (prRawStringIsNull(&send->data))
        return;
    PrStringView message = prRawStringView(&send->data);
    if (isResponse(message)) {
        prRawStringReset(&send->response);
        send->response = prRawStringCopy(message);
    } else if (send->received != nullptr) {
        send->received(send->context, message);
    }
    prRawStringReset(&send->data);
}

// Takes one line of the stream, without its line ending: a data line adds to the event, and an empty line ends it.
// Other fields, as the event's name, say nothing that the client uses.
void takeLine(Send* send, PrStringView line) {
    if (line.size == 0) {
        dispatchEvent(send);
        return;
    }
    if (!prStringStartsWith(line, "data:"))
        return;
    PrStringView value = prStringSlice(line, 5, line.size - 5);
    if (value.size != 0 && value.data[0] == ' ')
        value = prStringSlice(value, 1, value.size - 1);
    if (prRawStringIsNull(&send->data)) {
        send->data = prRawStringCopy(value);
    } else {
        prRawStringAppend(&send->data, "\n");
        prRawStringAppend(&send->data, value);
    }
}

// Takes the bytes of a stream that arrived, line by line.
void takeStream(Send* send, PrStringView bytes) {
    prRawStringAppend(&send->pending, bytes);
    PrStringView rest = prRawStringView(&send->pending);
    size_t used = 0;
    for (;;) {
        size_t end = prStringFindByte(prStringSlice(rest, used, rest.size - used), '\n');
        if (used + end >= rest.size)
            break;
        PrStringView line{rest.data + used, end};
        if (line.size != 0 && line.data[line.size - 1] == '\r')
            line.size -= 1;
        takeLine(send, line);
        used += end + 1;
    }
    PrRawString kept = prRawStringCopy(prStringSlice(rest, used, rest.size - used));
    prRawStringReset(&send->pending);
    send->pending = kept;
}

// Ends the message once its reply ended: a stream ends with its response, and a reply that does not stream is the
// response itself, an error of JSON-RPC included.
void ended(Send* send) {
    if (send->status == 202) {
        finish(send, PrStatus_Ok, "");
        return;
    }
    if (send->status == 401 || send->status == 403) {
        finish(send, PrStatus_NotAllowed, prRawStringView(&send->text));
        return;
    }
    if (send->streaming) {
        // A stream may end without the blank line after its last event.
        if (!prRawStringIsNull(&send->pending) && prRawStringView(&send->pending).size != 0)
            takeLine(send, prRawStringView(&send->pending));
        dispatchEvent(send);
        if (prRawStringIsNull(&send->response))
            finish(send, PrStatus_InvalidData, "The endpoint's stream ended without a response.");
        else
            finish(send, PrStatus_Ok, prRawStringView(&send->response));
        return;
    }
    PrStringView text = prRawStringView(&send->text);
    finish(send, isResponse(text) ? PrStatus_Ok : PrStatus_InvalidData, text);
}

void exchangeEvent(void* PR_NULLABLE context, PrHttpExchange* exchange, PrHttpEvent event) {
    Send* send = static_cast<Send*>(context);
    if (event == PrHttpEvent_Fail) {
        finish(send, PrStatus_Io, "The connection to the endpoint failed.");
        return;
    }
    if (event == PrHttpEvent_Response) {
        send->status = prHttpExchangeStatus(exchange);
        for (uint32_t i = 0; i < prHttpExchangeHeaderCount(exchange); ++i) {
            PrHttpHeader header = prHttpExchangeHeader(exchange, i);
            if (prAsciiEqualsFold(header.name, "Content-Type"))
                send->streaming = prStringStartsWith(header.value, "text/event-stream");
        }
    }
    uint8_t chunk[4096];
    for (size_t got; (got = prHttpExchangeRead(exchange, chunk, sizeof(chunk))) != 0;) {
        PrStringView bytes{reinterpret_cast<const char*>(chunk), got};
        if (send->streaming && send->status == 200)
            takeStream(send, bytes);
        else
            prRawStringAppend(&send->text, bytes);
    }
    if (event == PrHttpEvent_End)
        ended(send);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrMcpClient* prMcpClientCreate(const PrMcpClientDesc* desc) {
    Client* client = allocZeroed<Client>();
    client->http = desc->http;
    client->url = prRawStringCopy(desc->url);
    client->authorization = prRawStringNull();
    if (desc->token.size != 0) {
        client->authorization = prRawStringCopy("Bearer ");
        prRawStringAppend(&client->authorization, desc->token);
    }
    client->version = prRawStringNull();
    return client;
}

void prMcpClientDestroy(PrMcpClient* PR_NULLABLE client) {
    if (client == nullptr)
        return;
    Client* state = static_cast<Client*>(client);
    while (state->sends.count != 0)
        freeSend(state->sends.data[state->sends.count - 1]);
    state->sends.reset();
    prRawStringReset(&state->url);
    prRawStringReset(&state->authorization);
    prRawStringReset(&state->version);
    prMemoryFree(state);
}

PrStatus prMcpClientSend(PrMcpClient* client, const PrMcpClientSendDesc* desc, PrMcpClientSend* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    Client* state = static_cast<Client*>(client);
    // The header fields come from the message: its method, its version, or the agreed one, and its tool's name.
    PrJson* document = prJsonCreate();
    bool parsed = prJsonParse(document, desc->message, nullptr) && prJsonKind(document, 0) == PrJsonKind_Object;
    PrStringView method = parsed ? stringAt(document, prJsonMember(document, 0, "method")) : PrStringView{};
    if (method.size == 0) {
        prJsonDestroy(document);
        return PrStatus_InvalidData;
    }
    PrJsonValueIndex params = prJsonMember(document, 0, "params");
    PrStringView version = stringAt(document, prJsonMember(document, prJsonMember(document, params, "_meta"),
        kMetaVersion));
    if (version.size == 0 && !prRawStringIsNull(&state->version))
        version = prRawStringView(&state->version);
    PrStringView name{};
    if (method == "tools/call" || method == "prompts/get")
        name = stringAt(document, prJsonMember(document, params, "name"));
    else if (method == "resources/read")
        name = stringAt(document, prJsonMember(document, params, "uri"));

    Send* send = allocZeroed<Send>();
    send->client = state;
    send->body = prRawStringCopy(desc->message);
    send->version = version.size != 0 ? prRawStringCopy(version) : prRawStringNull();
    send->method = prRawStringCopy(method);
    send->name = name.size != 0 ? headerValue(name) : prRawStringNull();
    send->received = desc->received;
    send->done = desc->done;
    send->context = desc->context;
    send->initializing = method == "initialize";
    send->pending = prRawStringNull();
    send->data = prRawStringNull();
    send->response = prRawStringNull();
    send->text = prRawStringNull();
    prJsonDestroy(document);

    PrHttpHeader headers[6];
    uint32_t count = 0;
    headers[count++] = PrHttpHeader{"Content-Type", "application/json"};
    headers[count++] = PrHttpHeader{"Accept", "application/json, text/event-stream"};
    headers[count++] = PrHttpHeader{"Mcp-Method", prRawStringView(&send->method)};
    if (!prRawStringIsNull(&send->version))
        headers[count++] = PrHttpHeader{"MCP-Protocol-Version", prRawStringView(&send->version)};
    if (!prRawStringIsNull(&send->name))
        headers[count++] = PrHttpHeader{"Mcp-Name", prRawStringView(&send->name)};
    if (!prRawStringIsNull(&state->authorization))
        headers[count++] = PrHttpHeader{"Authorization", prRawStringView(&state->authorization)};
    PrStringView body = prRawStringView(&send->body);
    PrHttpRequestDesc request{
        .method = "POST",
        .url = prRawStringView(&state->url),
        .headers = headers,
        .headerCount = count,
        .body = PrByteView{reinterpret_cast<const uint8_t*>(body.data), body.size},
        .event = exchangeEvent,
        .context = send,
    };
    state->sends.push(send);
    PrStatus status = prHttpExchangeCreate(state->http, &request, &send->exchange);
    if (status != PrStatus_Ok) {
        freeSend(send);
        return status;
    }
    *out = send;
    return PrStatus_Ok;
}

void prMcpClientCancel(PrMcpClientSend* send) {
    freeSend(static_cast<Send*>(send));
}

void prMcpClientWriteRequest(PrJsonWriter* writer, uint64_t id, PrStringView method, PrStringView params) {
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "jsonrpc");
    prJsonWriterString(writer, "2.0");
    prJsonWriterKey(writer, "id");
    prJsonWriterNumber(writer, double(id));
    prJsonWriterKey(writer, "method");
    prJsonWriterString(writer, method);
    prJsonWriterKey(writer, "params");
    prJsonWriterBeginObject(writer);
    // The params' own _meta, as a progress token, keeps its members beside the version and the capabilities.
    PrJson* document = prJsonCreate();
    PrJsonValueIndex meta = kPrJsonMissing;
    if (params.size != 0 && prJsonParse(document, params, nullptr) && prJsonKind(document, 0) == PrJsonKind_Object) {
        for (PrJsonValueIndex key = prJsonFirst(document, 0); key != kPrJsonMissing; key = prJsonAfter(document, 0, key)) {
            if (prJsonString(document, key) == "_meta") {
                meta = key + 1;
                continue;
            }
            prJsonWriterKey(writer, prJsonString(document, key));
            prJsonWriterValue(writer, document, key + 1);
        }
    }
    prJsonWriterKey(writer, "_meta");
    prJsonWriterBeginObject(writer);
    if (meta != kPrJsonMissing && prJsonKind(document, meta) == PrJsonKind_Object) {
        for (PrJsonValueIndex key = prJsonFirst(document, meta); key != kPrJsonMissing;
                key = prJsonAfter(document, meta, key)) {
            PrStringView name = prJsonString(document, key);
            if (name == kMetaVersion || name == kMetaCapabilities)
                continue;
            prJsonWriterKey(writer, name);
            prJsonWriterValue(writer, document, key + 1);
        }
    }
    prJsonDestroy(document);
    prJsonWriterKey(writer, kMetaVersion);
    prJsonWriterString(writer, PR_MCP_PROTOCOL_VERSION);
    prJsonWriterKey(writer, kMetaCapabilities);
    prJsonWriterBeginObject(writer);
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
}
