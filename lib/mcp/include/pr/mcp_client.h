// MCP clients: a client of an MCP server's Streamable HTTP endpoint (pr/mcp_http.h), as the prax CLI drives an
// application's host, or forwards the messages of a client that speaks MCP over its standard streams.
//
// Each message goes to the endpoint in a POST of its own, with the header fields that the stateless revision asks for,
// which the client derives from the message: its protocol version, its method, and the name of the tool that it calls.
// A request's answer arrives as one JSON message, or as a stream of events whose messages before the response, such as
// notifications of progress, arrive first, each on its own. The client keeps no session. It remembers the version that
// an initialize response agreed on, which a legacy client's later messages carry in their header.
//
// A client follows the network's contract: it is used on its network's loop, and its functions run there.

#pragma once

#include "pr/base.h"
#include "pr/http.h"
#include "pr/json.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A client of one endpoint.
typedef struct PrMcpClient PrMcpClient;

// A message on its way to the endpoint, until its done function is called.
typedef struct PrMcpClientSend PrMcpClientSend;

// What a client sends to: the endpoint's URL, such as http://127.0.0.1:4100/mcp, and the bearer token that the endpoint
// requires, or empty for none. `http` makes the exchanges, and outlives the client.
typedef struct PrMcpClientDesc {
    PrHttp* http;
    PrStringView url;
    PrStringView token;
} PrMcpClientDesc;

// Creates a client, which copies the description's strings, or frees one, which abandons the messages on their way
// without calling their functions.
PrMcpClient* prMcpClientCreate(const PrMcpClientDesc* desc);
void prMcpClientDestroy(PrMcpClient* PR_NULLABLE client);

// Called with each message that the server sends while it answers a request, before its response, such as a
// notification of progress. The message is valid only during the call.
typedef void (*PrMcpClientMessageFn)(void* PR_NULLABLE context, PrStringView message);

// Called once a message's exchange ends: Ok with the response to a request, which may be an error of JSON-RPC, or with
// an empty response to a notification, which has none. NotAllowed if the endpoint refused the client's token or origin,
// Io if the connection failed, and InvalidData if the reply holds no response. `text` is the response, or what the
// endpoint said of the failure. It is valid only during the call.
typedef void (*PrMcpClientDoneFn)(void* PR_NULLABLE context, PrStatus status, PrStringView text);

// What to send: a JSON-RPC request or notification, which the client copies, and the functions that take its answer.
typedef struct PrMcpClientSendDesc {
    PrStringView message;
    PrMcpClientMessageFn PR_NULLABLE received;
    PrMcpClientDoneFn done;
    void* PR_NULLABLE context;
} PrMcpClientSendDesc;

// Sends a message and writes it, on its way, to `*out`. Returns InvalidData, calling nothing, if the message is not a
// JSON-RPC request or notification, and the errors of prHttpExchangeCreate if the exchange cannot start. On failure,
// `*out` is null.
PrStatus prMcpClientSend(PrMcpClient* client, const PrMcpClientSendDesc* desc, PrMcpClientSend* PR_NULLABLE* PR_NONNULL out);

// Abandons a message on its way: its functions are not called. The endpoint sees the request close, and cancels the
// call that it made.
void prMcpClientCancel(PrMcpClientSend* send);

// Writes a request of the stateless revision (PR_MCP_PROTOCOL_VERSION) with `id` and `method`. `params` is a JSON
// object of the request's parameters, or empty for none. The request's _meta adds the version and the client's
// capabilities, which are none.
void prMcpClientWriteRequest(PrJsonWriter* writer, uint64_t id, PrStringView method, PrStringView params);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
