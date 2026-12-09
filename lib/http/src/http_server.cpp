// HTTP servers: requests read from a listener's connections, and the responses that the application gives them.

#include "pr/http_server.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"

// C opaque types, which the server's own types extend.
struct PrHttpServer {};
struct PrHttpServerExchange {};

namespace pr_impl {

namespace {

// The most bytes of a request's head: its request line and its header fields.
constexpr uint32_t kHeadMaxBytes = 64 * 1024;

// The most content that a request carries when the server's description names no limit.
constexpr size_t kContentMaxBytes = 16 * 1024 * 1024;

// The bytes that one read takes from a connection at most.
constexpr uint32_t kReadChunkBytes = 64 * 1024;

struct Server;
struct Connection;

// A request and the state of its response. `head` holds the bytes of the request's head, which the method, the target
// and the header fields view.
struct Exchange : PrHttpServerExchange {
    Connection* connection;
    RawArray<char> head;
    PrStringView method;
    PrStringView target;
    RawArray<PrHttpHeader> headers;
    RawArray<uint8_t> content;
    bool headOnly;                  // the method is HEAD, whose response carries no content
    bool http10;                    // the request is HTTP/1.0's, which has no chunks
    bool keepAlive;                 // the connection reads another request once the response ends
    bool began;                     // the head of a response was written
    bool chunked;                   // the content of the response that began is written in chunks
};

// A connection that the listener accepted. `input` from `inputStart` holds what arrived and was not parsed. `depth`
// counts the server's frames on the stack that use the connection, and a connection closed while it is nonzero is freed
// once the outermost frame leaves.
struct Connection {
    Server* server;
    PrNetStream* stream;
    RawArray<uint8_t> input;
    uint32_t inputStart;
    Exchange* PR_NULLABLE exchange;     // the request whose response has not ended
    uint32_t depth;
    bool continued;                 // the peer was told to continue sending the content of the request it sends
    bool peerEnded;
    bool closing;                   // the connection finished sending, and closes once its bytes are handed over
    bool dead;
};

struct Server : PrHttpServer {
    PrNet* net;
    PrNetListener* listener;
    size_t maxContentBytes;
    PrHttpServerRequestFn request;
    PrHttpServerClosedFn PR_NULLABLE closed;
    void* PR_NULLABLE context;
    RawArray<Connection*> connections;
};

// The outcome of reading a request from a connection's input.
enum {
    Parse_Incomplete,
    Parse_Complete,
    Parse_Error,
};
typedef uint8_t Parse;

PrStringView reasonOf(uint16_t status) {
    switch (status) {
        case 100: return "Continue";
        case 101: return "Switching Protocols";
        case 200: return "OK";
        case 201: return "Created";
        case 202: return "Accepted";
        case 204: return "No Content";
        case 206: return "Partial Content";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 303: return "See Other";
        case 304: return "Not Modified";
        case 307: return "Temporary Redirect";
        case 308: return "Permanent Redirect";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 406: return "Not Acceptable";
        case 408: return "Request Timeout";
        case 409: return "Conflict";
        case 411: return "Length Required";
        case 413: return "Content Too Large";
        case 415: return "Unsupported Media Type";
        case 421: return "Misdirected Request";
        case 422: return "Unprocessable Content";
        case 429: return "Too Many Requests";
        case 431: return "Request Header Fields Too Large";
        case 500: return "Internal Server Error";
        case 501: return "Not Implemented";
        case 502: return "Bad Gateway";
        case 503: return "Service Unavailable";
        case 504: return "Gateway Timeout";
        case 505: return "HTTP Version Not Supported";
        default: return "";
    }
}

// Returns true if a response of `status` carries no content (rfc 9110 section 6.4.1).
bool hasNoContent(uint16_t status) {
    return status < 200 || status == 204 || status == 304;
}

bool isTokenChar(char c) {
    if (prAsciiIsDigit(c) || prAsciiIsLetter(c))
        return true;
    for (char allowed : PrStringView("!#$%&'*+-.^_`|~")) {
        if (c == allowed)
            return true;
    }
    return false;
}

bool isToken(PrStringView text) {
    if (text.size == 0)
        return false;
    for (char c : text) {
        if (!isTokenChar(c))
            return false;
    }
    return true;
}

PrStringView trimSpace(PrStringView text) {
    size_t start = 0;
    size_t end = text.size;
    while (start < end && (text.data[start] == ' ' || text.data[start] == '\t'))
        ++start;
    while (end > start && (text.data[end - 1] == ' ' || text.data[end - 1] == '\t'))
        --end;
    return prStringSlice(text, start, end - start);
}

// Returns true if the comma-separated `list` holds `token`, without regard to ASCII case.
bool listHas(PrStringView list, PrStringView token) {
    size_t at = 0;
    while (at <= list.size) {
        size_t end = at;
        while (end < list.size && list.data[end] != ',')
            ++end;
        if (prAsciiEqualsFold(trimSpace(prStringSlice(list, at, end - at)), token))
            return true;
        at = end + 1;
    }
    return false;
}

// Returns the value of the first field named `name` in `headers`, or the null view.
PrStringView valueOf(const RawArray<PrHttpHeader>& headers, PrStringView name) {
    for (const PrHttpHeader& header : headers) {
        if (prAsciiEqualsFold(header.name, name))
            return header.value;
    }
    return PrStringView{};
}

// Reads a decimal length, and returns false if `text` is not one or exceeds `limit`, which sets `tooLarge`.
bool parseLength(PrStringView text, size_t limit, size_t* out, bool* tooLarge) {
    if (text.size == 0)
        return false;
    size_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9')
            return false;
        if (value > (limit - size_t(c - '0')) / 10) {
            *tooLarge = true;
            return false;
        }
        value = value * 10 + size_t(c - '0');
    }
    *out = value;
    return true;
}

// Returns the offset just past the line that starts at `at` in `bytes`, which ends with CRLF, or SIZE_MAX if the bytes
// hold no line end yet. `line` receives the line without its end.
size_t lineAt(PrByteView bytes, size_t at, PrStringView* line) {
    for (size_t i = at; i + 1 < bytes.size; ++i) {
        if (bytes.data[i] == '\r' && bytes.data[i + 1] == '\n') {
            *line = PrStringView{reinterpret_cast<const char*>(bytes.data) + at, i - at};
            return i + 2;
        }
    }
    return SIZE_MAX;
}

// Decodes chunked content (rfc 9112 section 7.1) from `at` in `bytes` into `out`, and writes the offset past its
// trailer section to `end`. Returns Incomplete if the bytes end first, and Error with `status` for content that is
// malformed or larger than `limit`.
Parse decodeChunks(PrByteView bytes, size_t at, size_t limit, RawArray<uint8_t>* out, size_t* end, uint16_t* status) {
    out->clear();
    for (;;) {
        PrStringView line{};
        size_t next = lineAt(bytes, at, &line);
        if (next == SIZE_MAX)
            return Parse_Incomplete;
        size_t semicolon = prStringFindByte(line, ';');
        PrStringView digits = trimSpace(prStringSlice(line, 0, semicolon));
        if (digits.size == 0 || digits.size > 15) {
            *status = 400;
            return Parse_Error;
        }
        size_t size = 0;
        for (char c : digits) {
            if (!prAsciiIsHexDigit(c)) {
                *status = 400;
                return Parse_Error;
            }
            size = size * 16 + prAsciiHexValue(c);
        }
        at = next;
        if (size == 0) {
            // The trailer section ends with an empty line. Its fields are read past, and not kept.
            for (;;) {
                next = lineAt(bytes, at, &line);
                if (next == SIZE_MAX)
                    return Parse_Incomplete;
                at = next;
                if (line.size == 0) {
                    *end = at;
                    return Parse_Complete;
                }
            }
        }
        if (size > limit - out->count) {
            *status = 413;
            return Parse_Error;
        }
        if (bytes.size - at < size + 2)
            return Parse_Incomplete;
        if (bytes.data[at + size] != '\r' || bytes.data[at + size + 1] != '\n') {
            *status = 400;
            return Parse_Error;
        }
        out->append(bytes.data + at, uint32_t(size));
        at += size + 2;
    }
}

void freeExchange(Exchange* exchange) {
    exchange->head.reset();
    exchange->headers.reset();
    exchange->content.reset();
    prMemoryFree(exchange);
}

void write(Connection* connection, PrStringView text) {
    prNetStreamWrite(connection->stream, PrByteView{reinterpret_cast<const uint8_t*>(text.data), text.size});
}

// Frees a connection that no frame uses, and its stream. The exchange that it holds is freed without a word: the caller
// tells the application first.
void freeConnection(Connection* connection) {
    Server* server = connection->server;
    server->connections.removeFirst(connection);
    if (connection->exchange != nullptr)
        freeExchange(connection->exchange);
    prNetStreamDestroy(connection->stream);
    connection->input.reset();
    prMemoryFree(connection);
}

// Closes the connection at once. The application hears that its exchange closed, if one has not ended.
void abandon(Connection* connection) {
    if (connection->dead)
        return;
    connection->dead = true;
    Exchange* exchange = connection->exchange;
    if (exchange != nullptr && connection->server->closed != nullptr)
        connection->server->closed(connection->server->context, exchange);
    if (connection->depth == 0)
        freeConnection(connection);
}

// Ends what the connection sends, and closes it once its bytes are handed over.
void finish(Connection* connection) {
    if (connection->closing || connection->dead)
        return;
    connection->closing = true;
    prNetStreamFinish(connection->stream);
    if (prNetStreamQueued(connection->stream) == 0)
        abandon(connection);
}

// Writes the head of a response to `exchange`, with the fields that frame it: `length`, the content's length, unless
// `chunked`, or neither if `framed` is false.
void writeHead(Exchange* exchange, uint16_t status, const PrHttpHeader* PR_NULLABLE headers, uint32_t headerCount,
        bool framed, bool chunked, size_t length) {
    PR_ASSERT(status >= 200 && status <= 999 && !exchange->began);
    exchange->began = true;
    Connection* connection = exchange->connection;
    PrRawString head = prRawStringCopy("HTTP/1.1 ");
    prRawStringAppendU64(&head, status, 10);
    prRawStringAppend(&head, " ");
    prRawStringAppend(&head, reasonOf(status));
    prRawStringAppend(&head, "\r\n");
    for (uint32_t i = 0; i < headerCount; ++i) {
        const PrHttpHeader& header = headers[i];
        PR_ASSERT(isToken(header.name));
        if (prAsciiEqualsFold(header.name, "Content-Length") || prAsciiEqualsFold(header.name, "Transfer-Encoding") ||
                prAsciiEqualsFold(header.name, "Connection"))
            continue;
        prRawStringAppend(&head, header.name);
        prRawStringAppend(&head, ": ");
        prRawStringAppend(&head, header.value);
        prRawStringAppend(&head, "\r\n");
    }
    if (framed && chunked) {
        prRawStringAppend(&head, "Transfer-Encoding: chunked\r\n");
    } else if (framed) {
        prRawStringAppend(&head, "Content-Length: ");
        prRawStringAppendU64(&head, length, 10);
        prRawStringAppend(&head, "\r\n");
    }
    if (!exchange->keepAlive)
        prRawStringAppend(&head, "Connection: close\r\n");
    prRawStringAppend(&head, "\r\n");
    write(connection, prRawStringView(&head));
    prRawStringReset(&head);
}

void pump(Connection* connection);

// Ends `exchange`, whose response was written, and reads the connection's next request, or closes it.
void endExchange(Exchange* exchange) {
    Connection* connection = exchange->connection;
    bool keepAlive = exchange->keepAlive;
    freeExchange(exchange);
    connection->exchange = nullptr;
    if (!keepAlive || connection->peerEnded) {
        ++connection->depth;
        finish(connection);
        --connection->depth;
        if (connection->dead && connection->depth == 0)
            freeConnection(connection);
        return;
    }
    pump(connection);
}

// Answers a request that the server could not read with `status`, and closes the connection.
void refuse(Connection* connection, uint16_t status) {
    PrRawString head = prRawStringCopy("HTTP/1.1 ");
    prRawStringAppendU64(&head, status, 10);
    prRawStringAppend(&head, " ");
    prRawStringAppend(&head, reasonOf(status));
    prRawStringAppend(&head, "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    write(connection, prRawStringView(&head));
    prRawStringReset(&head);
    finish(connection);
}

// Reads the request at the start of the connection's input into a new exchange. Returns Incomplete if more must arrive,
// or Error with the status to answer.
Parse parseRequest(Connection* connection, Exchange** out, uint16_t* status) {
    Server* server = connection->server;
    PrByteView input{connection->input.data + connection->inputStart, connection->input.count - connection->inputStart};
    // Empty lines before a request line are ignored (rfc 9112 section 2.2).
    size_t skipped = 0;
    while (skipped + 1 < input.size && input.data[skipped] == '\r' && input.data[skipped + 1] == '\n')
        skipped += 2;
    size_t headEnd = SIZE_MAX;
    for (size_t i = skipped; i + 3 < input.size; ++i) {
        if (input.data[i] == '\r' && input.data[i + 1] == '\n' && input.data[i + 2] == '\r' && input.data[i + 3] == '\n') {
            headEnd = i + 4;
            break;
        }
    }
    if (headEnd == SIZE_MAX) {
        if (input.size - skipped > kHeadMaxBytes) {
            *status = 431;
            return Parse_Error;
        }
        return Parse_Incomplete;
    }
    if (headEnd - skipped > kHeadMaxBytes) {
        *status = 431;
        return Parse_Error;
    }

    Exchange* exchange = allocZeroed<Exchange>();
    exchange->connection = connection;
    exchange->head.append(reinterpret_cast<const char*>(input.data) + skipped, uint32_t(headEnd - skipped));
    PrByteView head{reinterpret_cast<const uint8_t*>(exchange->head.data), exchange->head.count};
    auto fail = [&](uint16_t code) {
        freeExchange(exchange);
        *status = code;
        return Parse_Error;
    };

    // The request line: a method, a target and a version, separated by single spaces.
    PrStringView line{};
    size_t at = lineAt(head, 0, &line);
    size_t firstSpace = prStringFindByte(line, ' ');
    size_t secondSpace = line.size;
    if (firstSpace < line.size)
        secondSpace = firstSpace + 1 + prStringFindByte(prStringSlice(line, firstSpace + 1, line.size - firstSpace - 1), ' ');
    if (firstSpace >= line.size || secondSpace >= line.size)
        return fail(400);
    exchange->method = prStringSlice(line, 0, firstSpace);
    exchange->target = prStringSlice(line, firstSpace + 1, secondSpace - firstSpace - 1);
    PrStringView version = prStringSlice(line, secondSpace + 1, line.size - secondSpace - 1);
    if (!isToken(exchange->method) || exchange->target.size == 0 || prStringFindByte(exchange->target, ' ') <
            exchange->target.size)
        return fail(400);
    bool http11 = version == "HTTP/1.1";
    if (!http11 && version != "HTTP/1.0")
        return fail(prStringStartsWith(version, "HTTP/") ? 505 : 400);

    // The header fields, each a name, a colon, and a value with the white space around it trimmed. A line folded onto
    // the one before is malformed (rfc 9112 section 5.2).
    while (at < head.size) {
        at = lineAt(head, at, &line);
        if (line.size == 0)
            break;
        size_t colon = prStringFindByte(line, ':');
        if (colon >= line.size)
            return fail(400);
        PrStringView name = prStringSlice(line, 0, colon);
        if (!isToken(name))
            return fail(400);
        exchange->headers.push(PrHttpHeader{
            .name = name,
            .value = trimSpace(prStringSlice(line, colon + 1, line.size - colon - 1)),
        });
    }

    PrStringView connectionField = valueOf(exchange->headers, "Connection");
    exchange->keepAlive = http11 ? !listHas(connectionField, "close") : listHas(connectionField, "keep-alive");
    exchange->headOnly = exchange->method == "HEAD";
    exchange->http10 = !http11;

    // The content: chunked, or of a length, or none (rfc 9112 section 6.3).
    PrStringView coding = valueOf(exchange->headers, "Transfer-Encoding");
    PrStringView lengthField = valueOf(exchange->headers, "Content-Length");
    bool chunked = coding.data != nullptr;
    if (chunked && (lengthField.data != nullptr || !prAsciiEqualsFold(coding, "chunked") || !http11))
        return fail(coding.data != nullptr && !prAsciiEqualsFold(coding, "chunked") ? 501 : 400);
    size_t length = 0;
    bool tooLarge = false;
    if (lengthField.data != nullptr && !parseLength(lengthField, server->maxContentBytes, &length, &tooLarge))
        return fail(tooLarge ? 413 : 400);

    bool expectsContent = chunked || length != 0;
    PrStringView expect = valueOf(exchange->headers, "Expect");
    if (expect.data != nullptr && !prAsciiEqualsFold(expect, "100-continue"))
        return fail(417);
    size_t end = headEnd;
    Parse parse = Parse_Complete;
    if (chunked) {
        parse = decodeChunks(input, headEnd, server->maxContentBytes, &exchange->content, &end, status);
        if (parse == Parse_Error) {
            freeExchange(exchange);
            return Parse_Error;
        }
    } else if (input.size - headEnd < length) {
        parse = Parse_Incomplete;
    } else {
        exchange->content.append(input.data + headEnd, uint32_t(length));
        end = headEnd + length;
    }
    if (parse == Parse_Incomplete) {
        // A peer that waits to be told to send its content is told once.
        if (expect.data != nullptr && expectsContent && !connection->continued && http11) {
            connection->continued = true;
            write(connection, "HTTP/1.1 100 Continue\r\n\r\n");
        }
        freeExchange(exchange);
        return Parse_Incomplete;
    }
    connection->inputStart += uint32_t(end);
    if (connection->inputStart == connection->input.count) {
        connection->input.clear();
        connection->inputStart = 0;
    }
    connection->continued = false;
    *out = exchange;
    return Parse_Complete;
}

// Reads the requests that the connection's input holds, one at a time, and hands each to the application. Stops while a
// response has not ended.
void pump(Connection* connection) {
    ++connection->depth;
    while (!connection->dead && !connection->closing && connection->exchange == nullptr) {
        Exchange* exchange = nullptr;
        uint16_t status = 0;
        Parse parse = parseRequest(connection, &exchange, &status);
        if (parse == Parse_Error) {
            refuse(connection, status);
            break;
        }
        if (parse == Parse_Incomplete) {
            if (connection->peerEnded)
                finish(connection);
            break;
        }
        connection->exchange = exchange;
        Server* server = connection->server;
        server->request(server->context, exchange);
    }
    --connection->depth;
    if (connection->dead && connection->depth == 0)
        freeConnection(connection);
}

void readAll(Connection* connection) {
    for (;;) {
        uint32_t at = connection->input.count;
        connection->input.resize(at + kReadChunkBytes);
        size_t got = prNetStreamRead(connection->stream, connection->input.data + at, kReadChunkBytes);
        connection->input.resize(at + uint32_t(got));
        if (got == 0)
            return;
    }
}

void onStream(void* PR_NULLABLE context, PrNetStream*, PrNetStreamEvent event) {
    Connection* connection = static_cast<Connection*>(context);
    ++connection->depth;
    switch (event) {
        case PrNetStreamEvent_Readable:
            readAll(connection);
            pump(connection);
            break;
        case PrNetStreamEvent_End:
            readAll(connection);
            connection->peerEnded = true;
            pump(connection);
            // A peer that ends while a response is owed is gone, as clients of HTTP/1.1 do not end their side alone.
            if (!connection->dead && connection->exchange != nullptr)
                abandon(connection);
            break;
        case PrNetStreamEvent_Writable:
            if (connection->closing)
                abandon(connection);
            break;
        case PrNetStreamEvent_Fail:
            abandon(connection);
            break;
        default:
            break;
    }
    --connection->depth;
    if (connection->dead && connection->depth == 0)
        freeConnection(connection);
}

void onAccept(void* PR_NULLABLE context, PrNetListener*, PrNetStream* stream) {
    Server* server = static_cast<Server*>(context);
    Connection* connection = allocZeroed<Connection>();
    connection->server = server;
    connection->stream = stream;
    server->connections.push(connection);
    prNetStreamSetEvent(stream, onStream, connection);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStatus prHttpServerCreate(const PrHttpServerDesc* desc, PrHttpServer* PR_NULLABLE* PR_NONNULL out) {
    PR_ASSERT(desc->request != nullptr);
    *out = nullptr;
    Server* server = allocZeroed<Server>();
    server->net = desc->net;
    server->maxContentBytes = desc->maxContentBytes != 0 ? desc->maxContentBytes : kContentMaxBytes;
    server->request = desc->request;
    server->closed = desc->closed;
    server->context = desc->context;
    PrNetListenDesc listen{.host = desc->host, .port = desc->port, .accept = onAccept, .context = server};
    PrNetListener* listener = nullptr;
    PrStatus status = prNetListen(desc->net, &listen, &listener);
    if (status != PrStatus_Ok) {
        prMemoryFree(server);
        return status;
    }
    server->listener = listener;
    *out = server;
    return PrStatus_Ok;
}

void prHttpServerDestroy(PrHttpServer* PR_NULLABLE server) {
    if (server == nullptr)
        return;
    Server* state = static_cast<Server*>(server);
    prNetListenerDestroy(state->listener);
    while (state->connections.count != 0) {
        Connection* connection = state->connections.data[state->connections.count - 1];
        PR_ASSERT(connection->depth == 0);
        abandon(connection);
    }
    state->connections.reset();
    prMemoryFree(state);
}

uint16_t prHttpServerPort(const PrHttpServer* server) {
    return prNetListenerPort(static_cast<const Server*>(server)->listener);
}

PrStringView prHttpServerExchangeMethod(const PrHttpServerExchange* exchange) {
    return static_cast<const Exchange*>(exchange)->method;
}

PrStringView prHttpServerExchangeTarget(const PrHttpServerExchange* exchange) {
    return static_cast<const Exchange*>(exchange)->target;
}

uint32_t prHttpServerExchangeHeaderCount(const PrHttpServerExchange* exchange) {
    return static_cast<const Exchange*>(exchange)->headers.count;
}

PrHttpHeader prHttpServerExchangeHeader(const PrHttpServerExchange* exchange, uint32_t index) {
    const Exchange* state = static_cast<const Exchange*>(exchange);
    PR_ASSERT(index < state->headers.count);
    return state->headers.data[index];
}

PrStringView prHttpServerExchangeHeaderValue(const PrHttpServerExchange* exchange, PrStringView name) {
    return valueOf(static_cast<const Exchange*>(exchange)->headers, name);
}

PrByteView prHttpServerExchangeContent(const PrHttpServerExchange* exchange) {
    const Exchange* state = static_cast<const Exchange*>(exchange);
    return PrByteView{state->content.data, state->content.count};
}

void prHttpServerRespond(PrHttpServerExchange* exchange, uint16_t status, const PrHttpHeader* PR_NULLABLE headers,
        uint32_t headerCount, PrByteView content) {
    Exchange* state = static_cast<Exchange*>(exchange);
    bool empty = hasNoContent(status);
    writeHead(state, status, headers, headerCount, !empty, false, content.size);
    if (!empty && !state->headOnly)
        prNetStreamWrite(state->connection->stream, content);
    endExchange(state);
}

void prHttpServerBegin(PrHttpServerExchange* exchange, uint16_t status, const PrHttpHeader* PR_NULLABLE headers,
        uint32_t headerCount) {
    Exchange* state = static_cast<Exchange*>(exchange);
    bool empty = hasNoContent(status);
    // HTTP/1.0 has no chunks, so content that follows the head runs until the connection closes.
    if (state->http10)
        state->keepAlive = false;
    state->chunked = !empty && !state->headOnly && !state->http10;
    writeHead(state, status, headers, headerCount, !empty && !state->http10, true, 0);
}

void prHttpServerWrite(PrHttpServerExchange* exchange, PrByteView bytes) {
    Exchange* state = static_cast<Exchange*>(exchange);
    PR_ASSERT(state->began);
    if (bytes.size == 0 || state->headOnly)
        return;
    Connection* connection = state->connection;
    if (!state->chunked) {
        prNetStreamWrite(connection->stream, bytes);
        return;
    }
    char size[kPrU64TextMaxBytes + 2];
    size_t digits = prU64Format(bytes.size, size, 16);
    size[digits] = '\r';
    size[digits + 1] = '\n';
    write(connection, PrStringView{size, digits + 2});
    prNetStreamWrite(connection->stream, bytes);
    write(connection, "\r\n");
}

void prHttpServerEnd(PrHttpServerExchange* exchange) {
    Exchange* state = static_cast<Exchange*>(exchange);
    PR_ASSERT(state->began);
    if (state->chunked)
        write(state->connection, "0\r\n\r\n");
    endExchange(state);
}
