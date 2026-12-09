// The Model Context Protocol (MCP): a server of tools that a client, such as an agent, lists and calls, over a
// transport (pr/mcp_http.h).
//
// A server speaks the stateless revision 2026-07-28, where each request carries its protocol version and the client's
// capabilities, and the earlier revisions back to 2025-03-26 for a client that opens with `initialize`. It serves the
// requests of both on one endpoint, telling them apart by each request, and keeps no session: a legacy client is served
// without one, as those revisions allow. It answers `server/discover`, `initialize`, `ping`, `tools/list`, `tools/call`
// and `subscriptions/listen`, and the cancellation and progress of tool calls.
//
// The application describes its tools and runs their calls. A call ends when its function returns, or later if the
// function defers it. A server and its calls are used on one thread, the loop of the network that its transport runs
// on, where its callbacks run.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/json.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The protocol revision that a server speaks first, and the earliest that it serves.
#define PR_MCP_PROTOCOL_VERSION "2026-07-28"
#define PR_MCP_PROTOCOL_VERSION_LEGACY "2025-11-25"

// A server of tools, which a transport serves to clients.
typedef struct PrMcpServer PrMcpServer;

// A call of a tool (`tools/call`), from the request until its result is sent.
typedef struct PrMcpCall PrMcpCall;

// Writes the server's tools to `tools`, each as an object of the protocol's Tool: its `name`, and its `inputSchema`, a
// JSON Schema of an object, with its `title`, `description`, `outputSchema` and `annotations` if it has them. The
// writer is in an array that the server opened.
typedef void (*PrMcpListToolsFn)(void* PR_NULLABLE context, PrJsonWriter* tools);

// Runs a call of a tool. The call ends as the function returns, unless the function defers it (prMcpCallDefer).
typedef void (*PrMcpCallToolFn)(void* PR_NULLABLE context, PrMcpCall* call);

// What a server is and what it serves. `instructions`, which may be empty, tells a client how to use the tools.
typedef struct PrMcpServerDesc {
    PrStringView name;
    PrStringView version;
    PrStringView instructions;
    PrMcpListToolsFn listTools;
    PrMcpCallToolFn callTool;
    void* PR_NULLABLE context;
} PrMcpServerDesc;

// Creates a server, which copies the strings of `desc`, or frees one. A server is freed after its transports.
PrMcpServer* prMcpServerCreate(const PrMcpServerDesc* desc);
void prMcpServerDestroy(PrMcpServer* PR_NULLABLE server);

// Tells the clients that listen for it that the list of tools changed, so that they list them again.
void prMcpServerToolsChanged(PrMcpServer* server);

// Return the name of the tool that the call runs, and its arguments: the object at `*object` of the returned document,
// or null for a call that passed none. The views are valid while the call lasts.
PrStringView prMcpCallTool(const PrMcpCall* call);
const PrJson* PR_NULLABLE prMcpCallArguments(const PrMcpCall* call, PrJsonValueIndex* object);

// Adds a text to the result's content.
void prMcpCallText(PrMcpCall* call, PrStringView text);

// Adds an image to the result's content: its encoded bytes, which the call copies, and their media type, such as
// "image/png".
void prMcpCallImage(PrMcpCall* call, PrByteView bytes, PrStringView mimeType);

// Gives the result structured content, the JSON text `json`, which conforms to the tool's output schema. The content
// also takes the text, for a client that reads only text.
void prMcpCallStructured(PrMcpCall* call, PrStringView json);

// Marks the result as the tool's failure (`isError`), with a text that says why, which the content takes.
void prMcpCallFail(PrMcpCall* call, PrStringView message);

// Answers the call with a protocol error instead of a result: the server has no tool of the call's name, or the
// arguments do not fit its schema. `message` says which.
void prMcpCallReject(PrMcpCall* call, PrStringView message);

// Reports the progress of a call whose client asked for it, `progress` of `total`, or of no known total if `total` is
// zero, with a message that may be empty. Progress only grows. Does nothing for a client that did not ask.
void prMcpCallProgress(PrMcpCall* call, double progress, double total, PrStringView message);

// Called if the client cancels a deferred call, or its transport loses it. The function stops what the call waits for
// and forgets it, which is freed after the function returns.
typedef void (*PrMcpCancelFn)(void* PR_NULLABLE context, PrMcpCall* call);

// Defers the call: it does not end as the call function returns, but when the application completes it. `cancel`, which
// may be null, hears if the call is cancelled first.
void prMcpCallDefer(PrMcpCall* call, PrMcpCancelFn PR_NULLABLE cancel, void* PR_NULLABLE context);

// Ends a deferred call, and sends its result. The call is freed.
void prMcpCallComplete(PrMcpCall* call);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
