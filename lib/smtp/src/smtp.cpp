// SMTP submission clients (RFC 6409 and RFC 5321).

#include "pr/smtp.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/base64.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

namespace pr_impl {

// The conversation's state: what the client is waiting for the server to answer.
enum {
    SmtpStage_Greeting,         // the server's greeting
    SmtpStage_Ehlo,
    SmtpStage_Idle,             // nothing; the next request may start
    SmtpStage_Auth,             // AUTH, or a response to an AUTH challenge
    SmtpStage_Mail,
    SmtpStage_Rcpt,
    SmtpStage_Data,
    SmtpStage_Body,             // the message's bytes and the terminating dot
    SmtpStage_Reset,            // RSET, after a message failed partway through
    SmtpStage_Refused,          // NOOP, whose reply fails a message that the server cannot take
    SmtpStage_Quit,
    SmtpStage_Closing,          // the server said that it is closing the connection (421): nothing more is sent
};
typedef uint8_t SmtpStage;

// Request kinds.
enum {
    SmtpRequestKind_Authenticate,
    SmtpRequestKind_Send,
    SmtpRequestKind_Quit,
};
typedef uint8_t SmtpRequestKind;

// A request: its kind and what it sends. A message's recipients are stored in `recipients`, each ending at the offset
// in `ends`.
struct SmtpRequest {
    uint32_t id;
    SmtpRequestKind kind;
    PrSaslClient* PR_NULLABLE sasl;
    PrSaslMechanism mechanism;
    PrTextBuffer from;
    PrTextBuffer recipients;
    RawArray<uint32_t> ends;
    PrTextBuffer bytes;
    uint32_t nextRecipient;
};

struct SmtpClient {
    PrNetStream* PR_NULLABLE stream;
    PrNetTimer* PR_NULLABLE timer;  // set while the client waits for a reply
    double timeout;                 // or zero for RFC 5321's
    size_t queued;                  // the bytes that the stream had yet to send when the timer was set
    PrSmtpClientFn PR_NULLABLE event;
    void* PR_NULLABLE context;
    PrTextBuffer domain;

    // Received bytes not yet read, and the lines of the reply being read.
    RawArray<uint8_t> input;
    PrTextBuffer replyText;
    uint32_t replyLines;            // the lines of the reply being read so far, which an empty one counts among
    PrTextBuffer ehlo;              // the EHLO reply's lines after the first, each ending with a line feed

    SmtpStage stage;
    RawArray<SmtpRequest> requests; // the running request is first
    bool running;                   // the first request has started
    uint32_t nextId;
    bool quitting;
    bool closed;
    bool inCallback;
    bool destroyPending;
};

namespace {

// The longest reply line that the client accepts, and the longest reply of several lines. Anything longer is a parse
// error, so that a server cannot make the client hold unbounded input.
constexpr uint32_t kMaxReplyLine = 4096;
constexpr uint32_t kMaxReply = 65536;

void freeRequest(SmtpRequest* request) {
    prTextBufferReset(&request->from);
    prTextBufferReset(&request->recipients);
    request->ends.reset();
    prTextBufferReset(&request->bytes);
}

void freeClient(SmtpClient* client) {
    prNetTimerDestroy(client->timer);
    for (SmtpRequest& request : client->requests)
        freeRequest(&request);
    client->requests.reset();
    client->input.reset();
    prTextBufferReset(&client->replyText);
    prTextBufferReset(&client->ehlo);
    prTextBufferReset(&client->domain);
    prMemoryFree(client);
}

// Calls the callback with `event`. Returns false if the callback destroyed the client, which is then freed.
bool deliver(SmtpClient* client, const PrSmtpEvent& event) {
    if (client->event == nullptr)
        return !client->destroyPending;
    client->inCallback = true;
    client->event(client->context, reinterpret_cast<PrSmtpClient*>(client), &event);
    client->inCallback = false;
    if (client->destroyPending) {
        freeClient(client);
        return false;
    }
    return true;
}

void write(SmtpClient* client, PrStringView bytes) {
    if (client->stream != nullptr && !client->closed)
        prNetStreamWrite(client->stream, prStringBytes(bytes));
}

void writeLine(SmtpClient* client, PrStringView a, PrStringView b = {}, PrStringView c = {}) {
    PrTextBuffer line = {};
    prTextBufferAppend(&line, a);
    prTextBufferAppend(&line, b);
    prTextBufferAppend(&line, c);
    prTextBufferAppend(&line, "\r\n");
    write(client, prTextBufferView(&line));
    prTextBufferReset(&line);
}

void appendBase64(PrStringView bytes, PrTextBuffer* out) {
    size_t size = prBase64EncodedSize(bytes.size);
    prTextBufferReserve(out, uint32_t(size));
    prBase64Encode(bytes, out->data + out->size, size);
    out->size += uint32_t(size);
}

bool isAscii(PrStringView text) {
    for (char c : text) {
        if (uint8_t(c) > 127)
            return false;
    }
    return true;
}

PrStringView extensionOf(const SmtpClient* client, PrStringView name) {
    PrStringView lines = prTextBufferView(&client->ehlo);
    for (size_t at = 0; at < lines.size;) {
        size_t end = at + prStringFindByte(prStringFrom(lines, at), '\n');
        PrStringView line = prStringSlice(lines, at, end - at);
        size_t space = prStringFindByte(line, ' ');
        if (prAsciiEqualsFold(prStringHead(line, space), name))
            return space < line.size ? prStringFrom(line, space + 1) : prStringFrom(line, line.size);
        at = end + 1;
    }
    return {};
}

// Reads the enhanced status code at the start of `text`, such as "5.7.8 ...", into `reply` (RFC 3463 section 2).
void readEnhanced(PrStringView text, PrSmtpReply* reply) {
    uint16_t parts[3] = {};
    size_t at = 0;
    for (uint32_t i = 0; i < 3; ++i) {
        size_t start = at;
        uint32_t value = 0;
        while (at < text.size && prAsciiIsDigit(text.data[at]) && at - start < 3)
            value = value * 10 + uint32_t(text.data[at++] - '0');
        if (at == start)
            return;
        parts[i] = uint16_t(value);
        bool last = i == 2;
        if (!last && (at >= text.size || text.data[at] != '.'))
            return;
        if (last && at < text.size && text.data[at] != ' ')
            return;
        ++at;
    }
    if (parts[0] < 2 || parts[0] > 5)
        return;
    reply->enhancedClass = parts[0];
    reply->enhancedSubject = parts[1];
    reply->enhancedDetail = parts[2];
}

bool startNext(SmtpClient* client);

// Ends the running request with `kind` and `reply`, and starts the next one. Returns false if the client was destroyed.
bool finish(SmtpClient* client, PrSmtpEventKind kind, const PrSmtpReply& reply, PrStringView recipient = {}) {
    SmtpRequest request = client->requests.data[0];
    client->requests.erase(0);
    client->running = false;
    PrSmtpEvent event = {};
    event.kind = kind;
    event.request = request.id;
    event.reply = reply;
    // The recipient points into the request's own buffer, which stays alive during the callback.
    event.recipient = recipient;
    bool alive = deliver(client, event);
    freeRequest(&request);
    if (!alive)
        return false;
    if (client->stage == SmtpStage_Idle)
        return startNext(client);
    return true;
}

PrStringView recipientAt(const SmtpRequest& request, uint32_t index) {
    uint32_t start = index == 0 ? 0 : request.ends.data[index - 1];
    return prStringSlice(prTextBufferView(&request.recipients), start, request.ends.data[index] - start);
}

// Returns true if the request's envelope holds an address that is not ASCII.
bool hasUtf8Address(const SmtpRequest& request) {
    return !isAscii(prTextBufferView(&request.from)) || !isAscii(prTextBufferView(&request.recipients));
}

// Returns why the server cannot take the request's message, or nothing. An address that is not ASCII needs SMTPUTF8
// (RFC 6531 section 3.4), and a message of 8-bit bytes needs 8BITMIME (RFC 6152 section 3), which SMTPUTF8 implies.
PrStringView refusalOf(const SmtpClient* client, const SmtpRequest& request) {
    bool utf8 = !extensionOf(client, "SMTPUTF8").isNull();
    if (hasUtf8Address(request) && !utf8)
        return "the server does not take addresses that are not ASCII";
    if (!isAscii(prTextBufferView(&request.bytes)) && !utf8 && extensionOf(client, "8BITMIME").isNull())
        return "the server takes only messages of 7-bit text";
    return {};
}

void sendMail(SmtpClient* client, SmtpRequest& request) {
    PrTextBuffer line = {};
    prTextBufferAppend(&line, "MAIL FROM:<");
    prTextBufferAppend(&line, prTextBufferView(&request.from));
    prTextBufferAppendChar(&line, '>');
    if (!extensionOf(client, "SIZE").isNull()) {
        prTextBufferAppend(&line, " SIZE=");
        prTextBufferAppendU64(&line, request.bytes.size, 10);
    }
    bool eightBit = !isAscii(prTextBufferView(&request.bytes));
    if (eightBit)
        prTextBufferAppend(&line, " BODY=8BITMIME");
    if (hasUtf8Address(request) || (eightBit && !extensionOf(client, "SMTPUTF8").isNull()))
        prTextBufferAppend(&line, " SMTPUTF8");
    writeLine(client, prTextBufferView(&line));
    prTextBufferReset(&line);
    client->stage = SmtpStage_Mail;
}

void sendRecipient(SmtpClient* client, SmtpRequest& request) {
    writeLine(client, "RCPT TO:<", recipientAt(request, request.nextRecipient), ">");
    client->stage = SmtpStage_Rcpt;
}

// Sends the message's bytes with every line ending in CRLF, adding a dot before each line that starts with one,
// followed by a line with a lone dot. A bare CR or LF becomes CRLF (RFC 5321 section 2.3.8), so that no server that
// ends lines at either can read a dot that the client did not double as the end of the message.
void sendBody(SmtpClient* client, const SmtpRequest& request) {
    PrStringView bytes = prTextBufferView(&request.bytes);
    PrTextBuffer out = {};
    prTextBufferReserve(&out, uint32_t(bytes.size + bytes.size / 32 + 8));
    bool lineStart = true;
    for (size_t at = 0; at < bytes.size; ++at) {
        char c = bytes.data[at];
        if (c == '\r' || c == '\n') {
            if (c == '\r' && at + 1 < bytes.size && bytes.data[at + 1] == '\n')
                ++at;
            prTextBufferAppend(&out, "\r\n");
            lineStart = true;
            continue;
        }
        if (lineStart && c == '.')
            prTextBufferAppendChar(&out, '.');
        prTextBufferAppendChar(&out, c);
        lineStart = false;
    }
    if (!lineStart)
        prTextBufferAppend(&out, "\r\n");
    prTextBufferAppend(&out, ".\r\n");
    write(client, prTextBufferView(&out));
    prTextBufferReset(&out);
    client->stage = SmtpStage_Body;
}

void sendAuthenticate(SmtpClient* client, SmtpRequest& request) {
    PrTextBuffer first = {};
    prSaslClientStart(request.sasl, &first);
    PrTextBuffer line = {};
    prTextBufferAppend(&line, "AUTH ");
    prTextBufferAppend(&line, prSaslMechanismName(request.mechanism));
    prTextBufferAppendChar(&line, ' ');
    // An empty initial response is written as `=` (RFC 4954 section 4).
    if (first.size == 0)
        prTextBufferAppendChar(&line, '=');
    else
        appendBase64(prTextBufferView(&first), &line);
    writeLine(client, prTextBufferView(&line));
    prTextBufferReset(&line);
    prTextBufferReset(&first);
    client->stage = SmtpStage_Auth;
}

// Starts the first request if one is waiting and none is running. Returns false if the client was destroyed.
bool startNext(SmtpClient* client) {
    // Nothing starts on a connection that QUIT is closing.
    if (client->running || client->requests.count == 0 || client->stage != SmtpStage_Idle || client->closed ||
            client->quitting)
        return true;
    client->running = true;
    SmtpRequest& request = client->requests.data[0];
    if (request.kind == SmtpRequestKind_Authenticate) {
        sendAuthenticate(client, request);
    } else if (request.kind == SmtpRequestKind_Send) {
        // A message that the server cannot take fails at NOOP's reply, so that the request fails as every request does,
        // from the client's reading, never during the call that made it.
        if (!refusalOf(client, request).isEmpty()) {
            writeLine(client, "NOOP");
            client->stage = SmtpStage_Refused;
        } else {
            sendMail(client, request);
        }
    } else {
        client->quitting = true;
        writeLine(client, "QUIT");
        client->stage = SmtpStage_Quit;
    }
    return true;
}

// Answers a challenge from the running AUTH with the mechanism's next message, or cancels the exchange with `*`.
void answerChallenge(SmtpClient* client, SmtpRequest& request, PrStringView text) {
    PrTextBuffer decoded = {};
    PrTextBuffer response = {};
    size_t size = 0;
    prTextBufferReserve(&decoded, uint32_t(prBase64DecodedCapacity(text.size) + 1));
    bool ok = prBase64Decode(prStringTrim(text), decoded.data, decoded.capacity, &size) && size <= decoded.capacity;
    decoded.size = ok ? uint32_t(size) : 0;
    ok = ok && prSaslClientStep(request.sasl, prTextBufferView(&decoded), &response) == PrStatus_Ok;
    if (ok) {
        PrTextBuffer line = {};
        appendBase64(prTextBufferView(&response), &line);
        writeLine(client, prTextBufferView(&line));
        prTextBufferReset(&line);
    } else {
        writeLine(client, "*");
    }
    prTextBufferReset(&decoded);
    prTextBufferReset(&response);
}

// Closes the client for the reason `error`, and reports it with `refusal`, the reply that refused the session, if one
// did.
void closeClient(SmtpClient* client, PrNetError error, const PrSmtpReply& refusal = {}) {
    if (client->closed)
        return;
    client->closed = true;
    prNetTimerCancel(client->timer);
    PrSmtpEvent event = {};
    event.kind = PrSmtpEventKind_Closed;
    event.error = error;
    event.reply = refusal;
    event.bodySent = client->stage == SmtpStage_Body;
    deliver(client, event);
}

// Handles a complete reply. Returns false if the client was destroyed or closed.
bool handleReply(SmtpClient* client, uint16_t code, PrStringView text) {
    PrSmtpReply reply = {.code = code, .text = text};
    readEnhanced(text, &reply);
    // Only a 2xx reply completes a command; DATA's 354, which asks for the message, is checked where DATA is.
    bool positive = code / 100 == 2;
    SmtpRequest* request = client->running ? &client->requests.data[0] : nullptr;
    // A server may close the connection at any time with 421 (RFC 5321 section 3.8), which says why: in reply to any
    // command, or while none waits for a reply. The running request fails with it, and the connection closes with it,
    // sending nothing more, as RSET or the next request would.
    if (code == 421 && client->stage != SmtpStage_Greeting) {
        client->stage = SmtpStage_Closing;
        if (request != nullptr && !finish(client, PrSmtpEventKind_Failed, reply))
            return false;
        closeClient(client, PrNetError_Reset, reply);
        return false;
    }
    switch (client->stage) {
        case SmtpStage_Greeting:
            if (code != 220) {
                closeClient(client, PrNetError_Protocol, reply);
                return false;
            }
            writeLine(client, "EHLO ", prTextBufferView(&client->domain));
            client->stage = SmtpStage_Ehlo;
            return true;
        case SmtpStage_Ehlo: {
            if (code != 250) {
                closeClient(client, PrNetError_Protocol, reply);
                return false;
            }
            // The lines after the first list the extensions.
            size_t first = prStringFindByte(text, '\n');
            prTextBufferResize(&client->ehlo, 0);
            if (first < text.size) {
                prTextBufferAppend(&client->ehlo, prStringFrom(text, first + 1));
                prTextBufferAppendChar(&client->ehlo, '\n');
            }
            client->stage = SmtpStage_Idle;
            PrSmtpEvent event = {};
            event.kind = PrSmtpEventKind_Ready;
            event.reply = reply;
            return deliver(client, event) && startNext(client);
        }
        case SmtpStage_Auth:
            if (code == 334) {
                answerChallenge(client, *request, text);
                return true;
            }
            client->stage = SmtpStage_Idle;
            if (code == 235 && prSaslClientFinish(request->sasl, {}) != PrStatus_Ok) {
                PrSmtpReply refused = {
                    .code = 535,
                    .enhancedClass = 5,
                    .enhancedSubject = 7,
                    .enhancedDetail = 8,
                    .text = "the server did not prove that it knows the password",
                };
                return finish(client, PrSmtpEventKind_Failed, refused);
            }
            return finish(client, code == 235 ? PrSmtpEventKind_Done : PrSmtpEventKind_Failed, reply);
        case SmtpStage_Mail:
            if (!positive) {
                client->stage = SmtpStage_Idle;
                return finish(client, PrSmtpEventKind_Failed, reply);
            }
            request->nextRecipient = 0;
            sendRecipient(client, *request);
            return true;
        case SmtpStage_Rcpt:
            if (!positive) {
                // Reset the transaction before the next request (RFC 5321 section 4.1.1.5).
                writeLine(client, "RSET");
                client->stage = SmtpStage_Reset;
                return finish(client, PrSmtpEventKind_Failed, reply, recipientAt(*request, request->nextRecipient));
            }
            if (++request->nextRecipient < request->ends.count) {
                sendRecipient(client, *request);
            } else {
                writeLine(client, "DATA");
                client->stage = SmtpStage_Data;
            }
            return true;
        case SmtpStage_Data:
            if (code != 354) {
                writeLine(client, "RSET");
                client->stage = SmtpStage_Reset;
                return finish(client, PrSmtpEventKind_Failed, reply);
            }
            sendBody(client, *request);
            return true;
        case SmtpStage_Body:
            client->stage = SmtpStage_Idle;
            return finish(client, positive ? PrSmtpEventKind_Done : PrSmtpEventKind_Failed, reply);
        case SmtpStage_Reset:
            client->stage = SmtpStage_Idle;
            return startNext(client);
        case SmtpStage_Refused:
            client->stage = SmtpStage_Idle;
            return finish(client, PrSmtpEventKind_Failed, PrSmtpReply{.text = refusalOf(client, *request)});
        case SmtpStage_Quit:
            client->stage = SmtpStage_Idle;
            return finish(client, positive ? PrSmtpEventKind_Done : PrSmtpEventKind_Failed, reply);
        default:
            return true;
    }
}

// Reads the received bytes a chunk at a time, and handles each complete reply as it arrives. Returns false if the
// client was destroyed or closed.
bool readInput(SmtpClient* client) {
    uint8_t buffer[4096];
    while (!client->closed) {
        PrStringView bytes(reinterpret_cast<const char*>(client->input.data), client->input.count);
        size_t newline = prStringFindByte(bytes, '\n');
        if (newline == bytes.size) {
            if (bytes.size > kMaxReplyLine) {
                closeClient(client, PrNetError_Protocol);
                return false;
            }
            size_t size = client->stream != nullptr ? prNetStreamRead(client->stream, buffer, sizeof(buffer)) : 0;
            if (size == 0)
                return true;
            client->input.append(buffer, uint32_t(size));
            prNetTimerCancel(client->timer);
            continue;
        }
        PrStringView line = prStringTrimEndByte(prStringHead(bytes, newline), '\r');
        // A reply line is three digits followed by a hyphen if more lines follow, or by a space or nothing on the last
        // line (RFC 5321 section 4.2).
        bool digits = line.size >= 3 && prAsciiIsDigit(line.data[0]) && prAsciiIsDigit(line.data[1]) &&
            prAsciiIsDigit(line.data[2]);
        char mark = line.size > 3 ? line.data[3] : ' ';
        if (!digits || (mark != ' ' && mark != '-')) {
            closeClient(client, PrNetError_Protocol);
            return false;
        }
        if (client->replyText.size + line.size > kMaxReply) {
            closeClient(client, PrNetError_Protocol);
            return false;
        }
        if (client->replyLines != 0)
            prTextBufferAppendChar(&client->replyText, '\n');
        prTextBufferAppend(&client->replyText, prStringFrom(line, 4));
        ++client->replyLines;
        uint16_t code = uint16_t((line.data[0] - '0') * 100 + (line.data[1] - '0') * 10 + (line.data[2] - '0'));
        client->input.erase(0, uint32_t(newline + 1));
        if (mark == '-')
            continue;
        // Copy the text out, so that the reply buffer can be reused for the next reply while the callback runs.
        PrTextBuffer text = client->replyText;
        client->replyText = {};
        client->replyLines = 0;
        bool alive = handleReply(client, code, prTextBufferView(&text));
        prTextBufferReset(&text);
        if (!alive)
            return false;
    }
    return false;
}

// Returns how long the server may take to reply in the client's stage: the client's timeout, or RFC 5321's (section
// 4.5.3.2) for the command that the stage waits on.
double timeoutOf(const SmtpClient* client) {
    if (client->timeout > 0)
        return client->timeout;
    switch (client->stage) {
        case SmtpStage_Greeting:
        case SmtpStage_Data:
            return 2 * 60000;
        case SmtpStage_Body:
            return 10 * 60000;
        default:
            return 5 * 60000;
    }
}

// Sets the timer while the client waits for a reply, from when it began to wait or last heard from the server, and
// unsets it otherwise.
void watch(SmtpClient* client) {
    if (client->closed || client->stage == SmtpStage_Idle) {
        prNetTimerCancel(client->timer);
    } else if (!prNetTimerIsSet(client->timer)) {
        client->queued = client->stream != nullptr ? prNetStreamQueued(client->stream) : 0;
        prNetTimerSet(client->timer, timeoutOf(client));
    }
}

// Closes the client once its server stayed silent too long, unless what the client wrote is still going out: a large
// message takes a while to send, and the server replies only once it has all of it.
void silent(void* PR_NULLABLE context) {
    SmtpClient* client = static_cast<SmtpClient*>(context);
    size_t queued = client->stream != nullptr ? prNetStreamQueued(client->stream) : 0;
    if (queued < client->queued) {
        client->queued = queued;
        prNetTimerSet(client->timer, timeoutOf(client));
        return;
    }
    closeClient(client, PrNetError_TimedOut);
}

void onStream(void* PR_NULLABLE context, PrNetStream*, PrNetStreamEvent event) {
    SmtpClient* client = static_cast<SmtpClient*>(context);
    if (event == PrNetStreamEvent_Readable) {
        if (readInput(client))
            watch(client);
    } else if (event == PrNetStreamEvent_End) {
        if (readInput(client))
            closeClient(client, client->quitting ? PrNetError_None : PrNetError_Reset);
    } else if (event == PrNetStreamEvent_Fail) {
        closeClient(client, prNetStreamError(client->stream));
    }
}

uint32_t enqueue(SmtpClient* client, SmtpRequest request) {
    request.id = ++client->nextId;
    client->requests.push(request);
    startNext(client);
    watch(client);
    return request.id;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrSmtpClient : SmtpClient {};

PrSmtpClient* prSmtpClientCreate(const PrSmtpClientDesc* desc) {
    PrSmtpClient* client = allocZeroed<PrSmtpClient>();
    client->stream = desc->stream;
    client->event = desc->event;
    client->context = desc->context;
    client->timeout = desc->timeout;
    client->timer = prNetTimerCreate(desc->net, silent, static_cast<SmtpClient*>(client));
    prTextBufferAppend(&client->domain, prSmtpHelloDomain(desc->domain));
    client->stage = SmtpStage_Greeting;
    prNetStreamSetEvent(desc->stream, onStream, static_cast<SmtpClient*>(client));
    // If the server greeted the connection before TLS, it now waits for EHLO, which is sent once the stream opens.
    if (desc->greeted) {
        writeLine(client, "EHLO ", prTextBufferView(&client->domain));
        client->stage = SmtpStage_Ehlo;
    }
    watch(client);
    return client;
}

void prSmtpClientDestroy(PrSmtpClient* PR_NULLABLE client) {
    if (client == nullptr)
        return;
    prNetTimerCancel(client->timer);
    prNetStreamDestroy(client->stream);
    client->stream = nullptr;
    client->event = nullptr;
    if (client->inCallback)
        client->destroyPending = true;
    else
        freeClient(client);
}

bool prSmtpClientHasExtension(const PrSmtpClient* client, PrStringView name) {
    return !extensionOf(client, name).isNull();
}

PrStringView prSmtpClientExtension(const PrSmtpClient* client, PrStringView name) {
    return extensionOf(client, name);
}

uint32_t prSmtpClientAuthenticate(PrSmtpClient* client, PrSaslClient* sasl, PrSaslMechanism mechanism) {
    SmtpRequest request = {};
    request.kind = SmtpRequestKind_Authenticate;
    request.sasl = sasl;
    request.mechanism = mechanism;
    return enqueue(client, request);
}

bool prSmtpAddressIsValid(PrStringView address) {
    for (char c : address) {
        if (uint8_t(c) < 0x20 || c == 0x7f || c == '<' || c == '>')
            return false;
    }
    return true;
}

PrStringView prSmtpHelloDomain(PrStringView domain) {
    bool literal = domain.size >= 2 && domain.data[0] == '[' && domain.data[domain.size - 1] == ']';
    PrStringView inner = literal ? prStringSlice(domain, 1, domain.size - 2) : domain;
    bool valid = !inner.isEmpty();
    for (char c : inner)
        valid = valid && (prAsciiIsLetter(c) || prAsciiIsDigit(c) || c == '-' || c == '.' || (literal && c == ':'));
    return valid ? domain : PrStringView("[127.0.0.1]");
}

uint32_t prSmtpClientSend(PrSmtpClient* client, const PrSmtpMessage* message) {
    PR_ASSERT(message->recipientCount >= 1);
    if (!prSmtpAddressIsValid(message->from))
        return 0;
    for (uint32_t i = 0; i < message->recipientCount; ++i) {
        if (message->recipients[i].size == 0 || !prSmtpAddressIsValid(message->recipients[i]))
            return 0;
    }
    SmtpRequest request = {};
    request.kind = SmtpRequestKind_Send;
    prTextBufferAppend(&request.from, message->from);
    for (uint32_t i = 0; i < message->recipientCount; ++i) {
        prTextBufferAppend(&request.recipients, message->recipients[i]);
        request.ends.push(request.recipients.size);
    }
    prTextBufferAppend(&request.bytes, prStringFromBytes(message->bytes));
    return enqueue(client, request);
}

uint32_t prSmtpClientQuit(PrSmtpClient* client) {
    SmtpRequest request = {};
    request.kind = SmtpRequestKind_Quit;
    return enqueue(client, request);
}

void prSmtpRedactClientLine(PrSmtpRedaction* redaction, PrStringView line, PrTextBuffer* out) {
    if (redaction->data) {
        redaction->data = line != ".";
        prTextBufferAppend(out, line);
        return;
    }
    if (redaction->signingIn) {
        prTextBufferAppend(out, "<sign-in left out>");
        return;
    }
    size_t name = prStringFindByte(line, ' ');
    if (!prAsciiEqualsFold(prStringHead(line, name), "AUTH")) {
        prTextBufferAppend(out, line);
        return;
    }
    // Keep AUTH and its mechanism in the log. What follows is the answer to the server's challenge.
    redaction->signingIn = true;
    size_t mechanism = name < line.size ? name + 1 + prStringFindByte(prStringFrom(line, name + 1), ' ') : line.size;
    prTextBufferAppend(out, prStringHead(line, mechanism));
    if (mechanism < line.size)
        prTextBufferAppend(out, " <sign-in left out>");
}

void prSmtpRedactServerLine(PrSmtpRedaction* redaction, PrStringView line) {
    // A reply's last line has a space or nothing after its code; the lines before it have a hyphen (RFC 5321 section
    // 4.2.1).
    bool last = line.size == 3 || (line.size > 3 && line.data[3] == ' ');
    if (last && !prStringStartsWith(line, "334"))
        redaction->signingIn = false;
    redaction->data = redaction->data || (last && prStringStartsWith(line, "354"));
}
