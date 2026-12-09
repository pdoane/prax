// What a transport of MCP gives a server (pr/mcp.h): each message that a client sent, with the transport's headers, and
// a sink where the message's answer goes.

#pragma once

#include "pr/base.h"
#include "pr/mcp.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Where the answer to one message goes, at the start of the transport's state. The server calls one of `acceptFn` and
// `respondFn` once, after any `notifyFn`, unless the transport drops the sink first (mcpServerDrop). A sink of a
// listening request stays open for its notifications until the transport closes it (mcpServerClose).
//
// `acceptFn` answers a message that needs no response, as a notification does. `notifyFn` sends a message that goes
// with the request before its response, such as progress, which begins a stream. `respondFn` sends the response, which
// ends the sink, with `status` the HTTP status of a response that began no stream.
struct McpSink {
    void (*acceptFn)(McpSink* sink);
    void (*notifyFn)(McpSink* sink, PrStringView json);
    void (*respondFn)(McpSink* sink, uint16_t status, PrStringView json);
};

// The header fields of a request that the HTTP transport checks against its body, each the null view if the request
// lacks it or the transport has none.
struct McpHeaders {
    PrStringView protocolVersion;   // MCP-Protocol-Version
    PrStringView method;            // Mcp-Method
    PrStringView name;              // Mcp-Name
    bool http;                      // the transport is HTTP, which requires the fields of the stateless revision
};

// Handles the JSON text of one message, and answers it through `sink`.
void mcpServerReceive(PrMcpServer* server, PrStringView text, const McpHeaders& headers, McpSink* sink);

// Forgets a sink that the transport lost before it answered: cancels its call, or ends its listening.
void mcpServerDrop(PrMcpServer* server, McpSink* sink);

// Ends a sink that the transport closes while it waits: a listening request is answered with its final result, and a
// call is cancelled, with no answer.
void mcpServerClose(PrMcpServer* server, McpSink* sink);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
