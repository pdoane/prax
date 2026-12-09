// MCP's Streamable HTTP transport (pr/mcp.h): one endpoint on an HTTP server (pr/http_server.h), to which clients post
// their requests and notifications.
//
// The transport answers a request with JSON, or with a stream of server-sent events when the request asked for progress
// or listens for changes (`subscriptions/listen`). It answers a notification with 202. A legacy client's GET, which
// would open a stream of its own, and its DELETE, which would end a session, are answered with 405: the transport keeps
// no sessions. Closing the stream of a request cancels its call.
//
// It refuses a request whose Origin is not of the local machine (403), as a page that a browser shows on another site
// would send, and, if it has a token, a request that does not present it as a bearer token (401). A transport is used
// on its network's loop.

#pragma once

#include "pr/base.h"
#include "pr/mcp.h"
#include "pr/net.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A server's endpoint over HTTP.
typedef struct PrMcpHttp PrMcpHttp;

// Where the endpoint listens: a listener's address (PrNetListenDesc), and the path of the endpoint, such as "/mcp".
// Requests to other paths are answered with 404. If `token` is not empty, every request must present it in an
// Authorization field, as `Bearer <token>`.
typedef struct PrMcpHttpDesc {
    PrMcpServer* server;
    PrNet* net;
    PrStringView host;
    uint16_t port;
    PrStringView path;
    PrStringView token;
} PrMcpHttpDesc;

// Starts the endpoint, and writes it to `*out`. Returns what prHttpServerCreate returns when it cannot listen. On
// failure, `*out` is null.
PrStatus prMcpHttpCreate(const PrMcpHttpDesc* desc, PrMcpHttp* PR_NULLABLE* PR_NONNULL out);

// Ends the endpoint's streams, cancels the calls that wait, closes its connections and frees it.
void prMcpHttpDestroy(PrMcpHttp* PR_NULLABLE http);

// Returns the port that the endpoint listens on.
uint16_t prMcpHttpPort(const PrMcpHttp* http);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
