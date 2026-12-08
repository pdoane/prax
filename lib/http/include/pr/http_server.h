// HTTP servers: the requests that peers send to a listener of a network (pr/net.h), and the responses that the
// application gives them (rfc 9110, rfc 9112).
//
// A server speaks HTTP/1.1, and HTTP/1.0 to a peer that sends it. It reads a connection's requests one at a time: the
// next request is read once the response to the one before ends, so a peer may send requests ahead of their responses.
// A request reaches the application once its head and its whole content arrived, whether the content came with a length
// or in chunks. The server answers what it cannot hand over itself: a malformed request (400), a head too large (431),
// content too large (413), and a version other than 1.0 or 1.1 (505), and then closes the connection.
//
// A server follows the network's contract: it is created and used on the network's loop, where its callbacks run.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/http.h"
#include "pr/net.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A server of the connections that arrive at its listener.
typedef struct PrHttpServer PrHttpServer;

// A request that a server read, and the response that the application gives it. It lives until its response ends, or
// until its connection closes before then.
typedef struct PrHttpServerExchange PrHttpServerExchange;

// Called with each request, which the function answers now or later (prHttpServerRespond, prHttpServerBegin).
typedef void (*PrHttpServerRequestFn)(void* PR_NULLABLE context, PrHttpServerExchange* exchange);

// Called if the connection of an exchange closes before its response ends, as when the peer goes away or ends its side
// of the connection. The exchange is freed after the function returns, and the application forgets it.
typedef void (*PrHttpServerClosedFn)(void* PR_NULLABLE context, PrHttpServerExchange* exchange);

// Where a server listens, and what it hands requests to. `host` and `port` are a listener's (PrNetListenDesc).
// `maxContentBytes` limits a request's content, or zero for 16 MiB. `closed` may be null.
typedef struct PrHttpServerDesc {
    PrNet* net;
    PrStringView host;
    uint16_t port;
    size_t maxContentBytes;
    PrHttpServerRequestFn request;
    PrHttpServerClosedFn PR_NULLABLE closed;
    void* PR_NULLABLE context;
} PrHttpServerDesc;

// Starts a server listening as `desc` says, and writes it to `*out`. Returns what prNetListen returns when it cannot
// listen. On failure, `*out` is null.
PrStatus prHttpServerCreate(const PrHttpServerDesc* desc, PrHttpServer* PR_NULLABLE* PR_NONNULL out);

// Stops listening, closes the server's connections, and frees it. The closed function hears of each exchange whose
// response had not ended. Called outside the server's callbacks.
void prHttpServerDestroy(PrHttpServer* PR_NULLABLE server);

// Returns the port that the server listens on.
uint16_t prHttpServerPort(const PrHttpServer* server);

// Return the request's method, such as "POST", and its target as the peer sent it, such as "/mcp?session=1". The views
// are valid while the exchange lives.
PrStringView prHttpServerExchangeMethod(const PrHttpServerExchange* exchange);
PrStringView prHttpServerExchangeTarget(const PrHttpServerExchange* exchange);

// Return the request's header fields, in the order that they arrived. The views are valid while the exchange lives.
uint32_t prHttpServerExchangeHeaderCount(const PrHttpServerExchange* exchange);
PrHttpHeader prHttpServerExchangeHeader(const PrHttpServerExchange* exchange, uint32_t index);

// Returns the value of the first header field named `name`, matched without regard to ASCII case, or the null view if
// the request has none.
PrStringView prHttpServerExchangeHeaderValue(const PrHttpServerExchange* exchange, PrStringView name);

// Returns the request's whole content, decoded from chunks if it came in them. The view is valid while the exchange
// lives.
PrByteView prHttpServerExchangeContent(const PrHttpServerExchange* exchange);

// Sends the whole response: its status code, its header fields, and its content, which a response to HEAD leaves out.
// The server writes the fields that frame the message itself: Content-Length, Transfer-Encoding and Connection. The
// exchange ends, and is freed.
void prHttpServerRespond(PrHttpServerExchange* exchange, uint16_t status, const PrHttpHeader* PR_NULLABLE headers,
    uint32_t headerCount, PrByteView content);

// Sends the head of a response whose content follows as it is written, in chunks, such as a stream of server-sent
// events. The content ends with prHttpServerEnd. A response to HEAD, or one with a status that has no content, writes
// none.
void prHttpServerBegin(PrHttpServerExchange* exchange, uint16_t status, const PrHttpHeader* PR_NULLABLE headers,
    uint32_t headerCount);

// Sends `bytes` of the content of a response that began, as one chunk.
void prHttpServerWrite(PrHttpServerExchange* exchange, PrByteView bytes);

// Ends the content of a response that began. The exchange ends, and is freed.
void prHttpServerEnd(PrHttpServerExchange* exchange);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
