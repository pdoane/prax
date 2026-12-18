// IMAP clients (RFC 9051): sending commands, with their literals and continuations, and reading responses.

#include "pr/imap.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/base64.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "imap/src/imap_parser.h"
#include "imap/src/imap_read.h"

namespace pr_impl {

// Commands that use continuations other than for literals.
enum {
    ImapCommandKind_Plain,
    ImapCommandKind_Authenticate,   // continuations carry the SASL exchange
    ImapCommandKind_Idle,           // a continuation starts idling, and DONE ends it
};
typedef uint8_t ImapCommandKind;

// A command that has not completed: its bytes, how many have been sent, and where sending must wait for a continuation,
// as after the size of a synchronizing literal.
struct ImapCommand {
    uint32_t id;
    ImapCommandKind kind;
    PrTextBuffer bytes;
    uint32_t sent;
    RawArray<uint32_t> breaks;      // ascending offsets in `bytes` where sending waits

    // An IDLE's state: its continuation has arrived; DONE is to be sent as soon as it does; DONE was sent, and the IDLE
    // waits for its completion.
    bool idling;
    bool doneRequested;
    bool doneSent;

    // An AUTHENTICATE's SASL exchange: the caller's client; whether the exchange failed on the client's side, so that
    // an OK is reported as NO; and the first message, while it waits for the server's first continuation.
    PrSaslClient* PR_NULLABLE sasl;
    bool saslFailed;
    bool initialPending;
    PrTextBuffer initialResponse;
};

struct ImapClient {
    PrNetStream* PR_NULLABLE stream;
    PrNetTimer* PR_NULLABLE timer;  // set while the client waits on the server
    double timeout;
    size_t queued;                  // the bytes that the stream had yet to send when the timer was set
    bool heard;                     // the server has sent something: the greeting at least begun
    PrImapClientFn PR_NULLABLE event;
    void* PR_NULLABLE context;

    // Received bytes not yet read, and the framing of the first response in them. The arena holds what reading a
    // response allocates, and is cleared after the response's callback.
    RawArray<uint8_t> input;
    ImapFramer framer;
    Arena arena;

    RawArray<ImapCommand> commands;
    uint32_t nextId;

    // The command being built, and the offsets where it waits for continuations.
    PrTextBuffer building;
    RawArray<uint32_t> buildingBreaks;
    bool afterOpen;                 // the last token opened a list, so the next needs no space

    // The capabilities, as the words of the most recent capability list.
    PrTextBuffer capabilities;
    bool utf8Enabled;               // ENABLE turned on UTF8=ACCEPT
    bool rev2Enabled;               // ENABLE turned on IMAP4rev2

    bool sawBye;
    bool closed;
    bool inCallback;
    bool destroyPending;            // destroyed during a callback; freed when it returns
};

namespace {

// The longest string sent as a quoted string; longer strings are sent as literals.
constexpr size_t kMaxQuoted = 1024;

// The largest literal that LITERAL- lets a client send without waiting for a continuation (RFC 7888 section 4).
constexpr size_t kMaxLiteralMinus = 4096;

// The largest response that the client holds while it arrives, literals included, which a message's bytes fit in. A
// larger response closes the connection.
constexpr uint32_t kMaxResponseBytes = 512u << 20;

// The most bytes of a response outside its literals, such as a SEARCH of a very large folder. A larger response closes
// the connection.
constexpr uint32_t kMaxResponseText = 16u << 20;

// How long the server may stay silent while the client waits on it, unless the client's owner says otherwise.
constexpr double kDefaultTimeoutMilliseconds = 60000;

void appendNumber(PrTextBuffer* out, uint64_t number) {
    prTextBufferAppendU64(out, number, 10);
}

void freeCommand(ImapCommand* command) {
    prTextBufferReset(&command->bytes);
    command->breaks.reset();
    prTextBufferReset(&command->initialResponse);
}

void freeClient(ImapClient* client) {
    prNetTimerDestroy(client->timer);
    for (ImapCommand& command : client->commands)
        freeCommand(&command);
    client->commands.reset();
    client->input.reset();
    client->arena.reset();
    prTextBufferReset(&client->building);
    client->buildingBreaks.reset();
    prTextBufferReset(&client->capabilities);
    prMemoryFree(client);
}

// Calls the client's callback with `event`. Returns false if the callback destroyed the client, which is then freed.
bool deliver(ImapClient* client, const PrImapEvent& event) {
    if (client->event == nullptr)
        return !client->destroyPending;
    client->inCallback = true;
    client->event(client->context, reinterpret_cast<PrImapClient*>(client), &event);
    client->inCallback = false;
    if (client->destroyPending) {
        freeClient(client);
        return false;
    }
    return true;
}

void setCapabilities(ImapClient* client, const PrStringView* PR_NULLABLE words, uint32_t count) {
    prTextBufferResize(&client->capabilities, 0);
    for (uint32_t i = 0; i < count; ++i) {
        prTextBufferAppendChar(&client->capabilities, ' ');
        prTextBufferAppend(&client->capabilities, words[i]);
    }
    prTextBufferAppendChar(&client->capabilities, ' ');
}

bool hasCapability(const ImapClient* client, PrStringView name) {
    PrStringView words = prTextBufferView(&client->capabilities);
    for (size_t at = 0; at < words.size;) {
        size_t end = at + 1;
        while (end < words.size && words.data[end] != ' ')
            ++end;
        if (prAsciiEqualsFold(prStringSlice(words, at + 1, end - at - 1), name))
            return true;
        at = end;
    }
    return false;
}

// Returns true if `text` can be sent as a quoted string: short, a single line, without NUL, and ASCII unless the
// connection takes UTF-8 in quoted strings. IMAP4rev1 allows only 7-bit characters in them (RFC 3501 section 9) until
// UTF8=ACCEPT is enabled (RFC 6855 section 3), and IMAP4rev2 allows UTF-8 (RFC 9051 section 4.3). Returns true if the
// connection speaks IMAP4rev2: the client enabled it, or the server offers no other revision.
bool speaksRev2(const ImapClient* client) {
    return client->rev2Enabled || (hasCapability(client, "IMAP4rev2") && !hasCapability(client, "IMAP4rev1"));
}

bool isQuotable(const ImapClient* client, PrStringView text) {
    if (text.size > kMaxQuoted)
        return false;
    bool utf8 = client->utf8Enabled || speaksRev2(client);
    for (char c : text) {
        if (c == '\r' || c == '\n' || c == '\0' || (uint8_t(c) >= 0x80 && !utf8))
            return false;
    }
    return true;
}

void write(ImapClient* client, PrStringView bytes) {
    if (client->stream != nullptr && !client->closed)
        prNetStreamWrite(client->stream, prStringBytes(bytes));
}

// Returns true if the command must wait for a continuation at the offset sent so far.
bool isWaiting(const ImapCommand& command) {
    for (uint32_t offset : command.breaks) {
        if (offset == command.sent)
            return true;
    }
    return false;
}

// Sends the command's bytes from where sending stopped up to its next continuation wait, or to its end.
void sendUntilWait(ImapClient* client, ImapCommand* command) {
    uint32_t until = command->bytes.size;
    for (uint32_t offset : command->breaks) {
        if (offset > command->sent) {
            until = offset;
            break;
        }
    }
    write(client, prStringSlice(prTextBufferView(&command->bytes), command->sent, until - command->sent));
    command->sent = until;
}

// Sends what the commands can send, in order: each one up to its next continuation wait, which also holds back the
// commands after it.
void pump(ImapClient* client) {
    for (ImapCommand& command : client->commands) {
        // A running AUTHENTICATE or IDLE holds the connection until it completes: the server reads only the SASL
        // exchange, or DONE (RFC 2177), meanwhile.
        if (command.sent == command.bytes.size && command.kind != ImapCommandKind_Plain)
            return;
        if (command.sent == command.bytes.size)
            continue;
        if (isWaiting(command))
            return;
        sendUntilWait(client, &command);
        if (command.sent != command.bytes.size)
            return;
    }
}

uint32_t findCommand(const ImapClient* client, uint32_t id) {
    for (uint32_t i = 0; i < client->commands.count; ++i) {
        if (client->commands.data[i].id == id)
            return i;
    }
    return client->commands.count;
}

// Returns the index of the command that a continuation is for: a running AUTHENTICATE or IDLE, or otherwise the first
// command waiting for a continuation.
uint32_t continuationTarget(const ImapClient* client) {
    for (uint32_t i = 0; i < client->commands.count; ++i) {
        const ImapCommand& command = client->commands.data[i];
        if (command.sent == command.bytes.size && command.kind != ImapCommandKind_Plain)
            return i;
        if (command.sent != command.bytes.size)
            return i;
    }
    return client->commands.count;
}

void watch(ImapClient* client);

uint32_t enqueue(ImapClient* client, ImapCommandKind kind, PrStringView body, const RawArray<uint32_t>& breaks) {
    uint32_t id = ++client->nextId;
    ImapCommand command = {.id = id, .kind = kind, .bytes = {}, .sent = 0, .breaks = {}};
    prTextBufferReserve(&command.bytes, 12 + body.size + 2);
    prTextBufferAppendChar(&command.bytes, 'A');
    appendNumber(&command.bytes, id);
    prTextBufferAppendChar(&command.bytes, ' ');
    uint32_t tagSize = command.bytes.size;
    prTextBufferAppend(&command.bytes, body);
    prTextBufferAppend(&command.bytes, "\r\n");
    for (uint32_t offset : breaks)
        command.breaks.push(offset + tagSize);
    client->commands.push(command);
    pump(client);
    watch(client);
    return id;
}

// Answers a continuation of the running AUTHENTICATE, `command`, with the next message of its SASL exchange. Cancels
// the exchange with `*` if the challenge cannot be decoded or the mechanism rejects it (RFC 9051 section 6.2.2).
void answerAuthentication(ImapClient* client, ImapCommand& command, PrStringView challenge) {
    PrTextBuffer decoded = {};
    PrTextBuffer response = {};
    bool ok = command.sasl != nullptr;
    if (command.initialPending) {
        command.initialPending = false;
        prTextBufferAppend(&response, prTextBufferView(&command.initialResponse));
        prTextBufferReset(&command.initialResponse);
    } else {
        size_t size = 0;
        prTextBufferReserve(&decoded, uint32_t(prBase64DecodedCapacity(challenge.size)));
        ok = ok && prBase64Decode(challenge, decoded.data, decoded.capacity, &size) && size <= decoded.capacity;
        decoded.size = ok ? uint32_t(size) : 0;
        ok = ok && prSaslClientStep(command.sasl, prTextBufferView(&decoded), &response) == PrStatus_Ok;
    }
    if (!ok) {
        command.saslFailed = true;
        write(client, "*\r\n");
    } else {
        PrTextBuffer line = {};
        size_t encoded = prBase64EncodedSize(response.size);
        prTextBufferReserve(&line, uint32_t(encoded + 2));
        prBase64Encode(prTextBufferView(&response), line.data, encoded);
        line.size = uint32_t(encoded);
        prTextBufferAppend(&line, "\r\n");
        write(client, prTextBufferView(&line));
        prTextBufferReset(&line);
    }
    prTextBufferReset(&decoded);
    prTextBufferReset(&response);
}

void continueCommand(ImapClient* client, PrStringView text) {
    uint32_t index = continuationTarget(client);
    if (index == client->commands.count)
        return;
    ImapCommand& command = client->commands.data[index];
    if (command.sent != command.bytes.size) {
        // The server is ready for the literal that sending is waiting at.
        sendUntilWait(client, &command);
        if (command.sent == command.bytes.size)
            pump(client);
        return;
    }
    if (command.kind == ImapCommandKind_Authenticate) {
        answerAuthentication(client, command, text);
    } else if (command.kind == ImapCommandKind_Idle && !command.idling) {
        command.idling = true;
        if (command.doneRequested) {
            command.doneRequested = false;
            command.doneSent = true;
            write(client, "DONE\r\n");
        }
    }
}

// Returns the command number in `tag`, such as "A12", or zero if the tag is not one of the client's.
uint32_t commandOfTag(PrStringView tag) {
    if (tag.size < 2 || tag.data[0] != 'A' || tag.size > 11)
        return 0;
    uint64_t id = 0;
    for (size_t i = 1; i < tag.size; ++i) {
        if (!prAsciiIsDigit(tag.data[i]))
            return 0;
        id = id * 10 + uint64_t(tag.data[i] - '0');
    }
    return id <= UINT32_MAX ? uint32_t(id) : 0;
}

void closeClient(ImapClient* client, PrNetError error);

// Reads one framed response and reports it. Returns false if the client was destroyed or closed.
bool handleResponse(ImapClient* client, PrStringView bytes) {
    ImapLine line = {};
    if (!imapSplitLine(bytes, &line)) {
        closeClient(client, PrNetError_Protocol);
        return false;
    }
    if (line.kind == ImapLineKind_Continuation) {
        continueCommand(client, line.rest);
        return true;
    }
    if (line.kind == ImapLineKind_Untagged) {
        PrImapResponse response = {};
        if (!imapReadResponse(line.rest, &client->arena, &response)) {
            closeClient(client, PrNetError_Protocol);
            return false;
        }
        if (response.kind == PrImapResponseKind_Capability)
            setCapabilities(client, response.atoms, response.atomCount);
        for (uint32_t i = 0; response.kind == PrImapResponseKind_Enabled && i < response.atomCount; ++i) {
            PrStringView extension = response.atoms[i];
            if (prAsciiEqualsFold(extension, "IMAP4rev2"))
                client->rev2Enabled = true;
            if (prAsciiEqualsFold(extension, "UTF8=ACCEPT"))
                client->utf8Enabled = true;
        }
        if (response.kind == PrImapResponseKind_Status && response.status.code.name == "CAPABILITY")
            setCapabilities(client, response.status.code.atoms, response.status.code.atomCount);
        if (response.kind == PrImapResponseKind_Status && response.status.status == PrImapStatus_Bye)
            client->sawBye = true;
        PrImapEvent event = {};
        event.kind = PrImapEventKind_Response;
        event.response = &response;
        return deliver(client, event);
    }
    PrImapEvent event = {};
    event.kind = PrImapEventKind_Completed;
    if (!imapReadStatus(line.rest, &client->arena, &event.result)) {
        closeClient(client, PrNetError_Protocol);
        return false;
    }
    uint32_t id = commandOfTag(line.tag);
    uint32_t index = findCommand(client, id);
    if (index == client->commands.count)
        return true;
    ImapCommand& command = client->commands.data[index];
    if (event.result.code.name == "CAPABILITY")
        setCapabilities(client, event.result.code.atoms, event.result.code.atomCount);
    if (command.kind == ImapCommandKind_Authenticate) {
        // An OK authenticates the user; the mechanism must also have authenticated the server.
        bool verified = !command.saslFailed && command.sasl != nullptr &&
            prSaslClientFinish(command.sasl, {}) == PrStatus_Ok;
        if (event.result.status == PrImapStatus_Ok && !verified) {
            event.result.status = PrImapStatus_No;
            event.result.code = PrImapCode{
                .name = "AUTHENTICATIONFAILED",
                .text = {},
                .number = 0,
                .atoms = nullptr,
                .atomCount = 0,
            };
            event.result.text = "the server did not prove that it knows the password";
        }
    }
    event.command = id;
    freeCommand(&command);
    client->commands.erase(index);
    if (!deliver(client, event))
        return false;
    // The commands that waited behind it go now: behind an AUTHENTICATE or IDLE, or behind a literal that the server
    // refused instead of asking for it.
    pump(client);
    return true;
}

void closeClient(ImapClient* client, PrNetError error) {
    if (client->closed)
        return;
    client->closed = true;
    prNetTimerCancel(client->timer);
    PrImapEvent event = {};
    event.kind = PrImapEventKind_Closed;
    event.error = error;
    deliver(client, event);
}

// Reads the received bytes a chunk at a time, and reports each complete response as it arrives. A response that grows,
// or declares a literal that would grow it, past kMaxResponseBytes closes the connection, so that a server cannot make
// the client hold unbounded input. Returns false if the client was destroyed or closed.
bool readInput(ImapClient* client) {
    uint8_t buffer[16384];
    while (!client->closed) {
        uint32_t consumed = 0;
        for (;;) {
            PrStringView bytes(reinterpret_cast<const char*>(client->input.data + consumed), client->input.count - consumed);
            size_t size = imapFrame(&client->framer, bytes);
            if (size == 0)
                break;
            client->framer = ImapFramer{};
            bool alive = handleResponse(client, prStringHead(bytes, size));
            if (!alive || client->closed)
                return false;
            client->arena.clear();
            consumed += uint32_t(size);
        }
        client->input.erase(0, consumed);
        // The framer has scanned to where the response's last literal ends, which may be past what has arrived. A
        // response's text, outside its literals, is bounded far more tightly, since each of its values takes more room
        // than its bytes once parsed.
        PrStringView pending(reinterpret_cast<const char*>(client->input.data), client->input.count);
        if (client->input.count > kMaxResponseBytes || client->framer.lineStart > kMaxResponseBytes ||
                imapFramedText(&client->framer, pending) > kMaxResponseText) {
            closeClient(client, PrNetError_Protocol);
            return false;
        }
        size_t size = client->stream != nullptr ? prNetStreamRead(client->stream, buffer, sizeof(buffer)) : 0;
        if (size == 0)
            return true;
        client->input.append(buffer, uint32_t(size));
        client->heard = true;
        prNetTimerCancel(client->timer);
    }
    return false;
}

// Returns true if the client waits on the server: for its greeting, or for what answers a command in flight. An IDLE
// that the client has not ended waits on nothing, since the server may stay silent as long as nothing changes.
bool waitsOnServer(const ImapClient* client) {
    if (client->closed)
        return false;
    if (!client->heard)
        return true;
    for (const ImapCommand& command : client->commands) {
        if (!(command.kind == ImapCommandKind_Idle && command.idling && !command.doneSent))
            return true;
    }
    return false;
}

// Sets the timer while the client waits on the server, from when it began to wait or last heard from it, and unsets it
// otherwise.
void watch(ImapClient* client) {
    if (!waitsOnServer(client)) {
        prNetTimerCancel(client->timer);
    } else if (!prNetTimerIsSet(client->timer)) {
        client->queued = client->stream != nullptr ? prNetStreamQueued(client->stream) : 0;
        prNetTimerSet(client->timer, client->timeout);
    }
}

// Closes the client once its server stayed silent too long, unless what the client wrote is still going out, as a large
// APPEND takes a while to send.
void silent(void* PR_NULLABLE context) {
    ImapClient* client = static_cast<ImapClient*>(context);
    size_t queued = client->stream != nullptr ? prNetStreamQueued(client->stream) : 0;
    if (queued < client->queued) {
        client->queued = queued;
        prNetTimerSet(client->timer, client->timeout);
        return;
    }
    closeClient(client, PrNetError_TimedOut);
}

void onStream(void* PR_NULLABLE context, PrNetStream*, PrNetStreamEvent event) {
    ImapClient* client = static_cast<ImapClient*>(context);
    if (event == PrNetStreamEvent_Readable) {
        if (readInput(client))
            watch(client);
    } else if (event == PrNetStreamEvent_End) {
        if (readInput(client))
            closeClient(client, client->sawBye ? PrNetError_None : PrNetError_Reset);
    } else if (event == PrNetStreamEvent_Fail) {
        closeClient(client, prNetStreamError(client->stream));
    }
}

void addSeparator(ImapClient* client) {
    if (!client->afterOpen)
        prTextBufferAppendChar(&client->building, ' ');
    client->afterOpen = false;
}

// Returns true if `text`, a client line's command text, ends by announcing a literal, as "{12}", "{12+}" or "~{12}",
// whose size it writes to `*size`. Sets `*synchronizing` unless the client sends it without waiting (RFC 7888).
bool literalAnnounced(PrStringView text, uint64_t* size, bool* synchronizing) {
    if (text.size < 3 || text.data[text.size - 1] != '}')
        return false;
    size_t end = text.size - 1;
    *synchronizing = text.data[end - 1] != '+';
    if (!*synchronizing)
        --end;
    size_t start = end;
    while (start > 0 && prAsciiIsDigit(text.data[start - 1]) && end - start < 19)
        --start;
    if (start == end || start == 0 || text.data[start - 1] != '{')
        return false;
    *size = 0;
    for (size_t i = start; i < end; ++i)
        *size = *size * 10 + uint64_t(text.data[i] - '0');
    return true;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrImapClient : ImapClient {};

PrImapClient* prImapClientCreate(const PrImapClientDesc* desc) {
    PrImapClient* client = allocZeroed<PrImapClient>();
    client->stream = desc->stream;
    client->event = desc->event;
    client->context = desc->context;
    client->timeout = desc->timeout > 0 ? desc->timeout : kDefaultTimeoutMilliseconds;
    client->timer = prNetTimerCreate(desc->net, silent, static_cast<ImapClient*>(client));
    prNetStreamSetEvent(desc->stream, onStream, static_cast<ImapClient*>(client));
    watch(client);
    return client;
}

void prImapClientDestroy(PrImapClient* PR_NULLABLE client) {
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

bool prImapClientHasCapability(const PrImapClient* client, PrStringView name) {
    return hasCapability(client, name);
}

void prImapClientBegin(PrImapClient* client, PrStringView name) {
    prTextBufferResize(&client->building, 0);
    client->buildingBreaks.clear();
    prTextBufferAppend(&client->building, name);
    client->afterOpen = false;
}

void prImapClientAtom(PrImapClient* client, PrStringView text) {
    addSeparator(client);
    prTextBufferAppend(&client->building, text);
}

void prImapClientNumber(PrImapClient* client, uint64_t number) {
    addSeparator(client);
    appendNumber(&client->building, number);
}

void prImapClientString(PrImapClient* client, PrStringView text) {
    addSeparator(client);
    PrTextBuffer* out = &client->building;
    if (isQuotable(client, text)) {
        prTextBufferAppendChar(out, '"');
        for (char c : text) {
            if (c == '"' || c == '\\')
                prTextBufferAppendChar(out, '\\');
            prTextBufferAppendChar(out, c);
        }
        prTextBufferAppendChar(out, '"');
        return;
    }
    // A literal. It waits for the server's continuation unless the server takes it without one: any literal with
    // LITERAL+, or one of at most kMaxLiteralMinus bytes with LITERAL- (RFC 7888), which IMAP4rev2 includes (RFC 9051
    // section 4.3).
    bool minus = hasCapability(client, "LITERAL-") || speaksRev2(client);
    bool waits = !hasCapability(client, "LITERAL+") && !(minus && text.size <= kMaxLiteralMinus);
    prTextBufferAppendChar(out, '{');
    appendNumber(out, text.size);
    prTextBufferAppend(out, waits ? "}\r\n" : "+}\r\n");
    if (waits)
        client->buildingBreaks.push(out->size);
    prTextBufferAppend(out, text);
}

void prImapClientListBegin(PrImapClient* client) {
    addSeparator(client);
    prTextBufferAppendChar(&client->building, '(');
    client->afterOpen = true;
}

void prImapClientListEnd(PrImapClient* client) {
    prTextBufferAppendChar(&client->building, ')');
    client->afterOpen = false;
}

uint32_t prImapClientSend(PrImapClient* client) {
    return enqueue(client, ImapCommandKind_Plain, prTextBufferView(&client->building), client->buildingBreaks);
}

uint32_t prImapClientAuthenticate(PrImapClient* client, PrSaslClient* sasl, PrSaslMechanism mechanism) {
    PrTextBuffer first = {};
    prSaslClientStart(sasl, &first);
    PrTextBuffer body = {};
    prTextBufferAppend(&body, "AUTHENTICATE ");
    prTextBufferAppend(&body, prSaslMechanismName(mechanism));
    RawArray<uint32_t> breaks = {};
    bool initial = hasCapability(client, "SASL-IR");
    if (initial) {
        // An empty initial response is written as `=` (RFC 4959 section 3).
        prTextBufferAppendChar(&body, ' ');
        size_t encoded = prBase64EncodedSize(first.size);
        prTextBufferReserve(&body, uint32_t(encoded + 1));
        prBase64Encode(prTextBufferView(&first), body.data + body.size, encoded);
        body.size += uint32_t(encoded);
        if (first.size == 0)
            prTextBufferAppendChar(&body, '=');
    }
    // The exchange is the command's own, so that each AUTHENTICATE answers its continuations with its own messages,
    // whatever others wait.
    uint32_t id = enqueue(client, ImapCommandKind_Authenticate, prTextBufferView(&body), breaks);
    uint32_t index = findCommand(client, id);
    if (index != client->commands.count) {
        ImapCommand& command = client->commands.data[index];
        command.sasl = sasl;
        if (!initial) {
            // Without an initial response, the first SASL message answers the server's first, empty continuation.
            prTextBufferAppend(&command.initialResponse, prTextBufferView(&first));
            command.initialPending = true;
        }
    }
    prTextBufferReset(&first);
    prTextBufferReset(&body);
    breaks.reset();
    return id;
}

uint32_t prImapClientLogin(PrImapClient* client, PrStringView username, PrStringView password) {
    prImapClientBegin(client, "LOGIN");
    prImapClientString(client, username);
    prImapClientString(client, password);
    return prImapClientSend(client);
}

uint32_t prImapClientIdle(PrImapClient* client) {
    RawArray<uint32_t> breaks = {};
    uint32_t id = enqueue(client, ImapCommandKind_Idle, "IDLE", breaks);
    return id;
}

void prImapClientIdleDone(PrImapClient* client) {
    // The first IDLE that nothing has ended yet, which another IDLE queued behind it does not change.
    for (ImapCommand& command : client->commands) {
        if (command.kind != ImapCommandKind_Idle || command.doneSent || command.doneRequested)
            continue;
        if (command.idling) {
            command.doneSent = true;
            write(client, "DONE\r\n");
            watch(client);
        } else {
            command.doneRequested = true;
        }
        return;
    }
}

void prImapRedactClientLine(PrImapRedaction* redaction, PrStringView line, PrTextBuffer* out) {
    // A line that starts within a literal continues its command after the literal's bytes, and starts none.
    bool command = redaction->literal == 0;
    uint64_t taken = redaction->literal < line.size ? redaction->literal : line.size;
    redaction->literal -= taken;
    PrStringView text = prStringTrimEndByte(prStringTrimEndByte(line, '\n'), '\r');
    uint64_t size = 0;
    bool synchronizing = false;
    if (taken < text.size && literalAnnounced(prStringFrom(text, size_t(taken)), &size, &synchronizing)) {
        if (synchronizing)
            redaction->announced = size;
        else
            redaction->literal = size;
    }
    line = text;
    if (redaction->signingIn) {
        prTextBufferAppend(out, "<sign-in left out>");
        return;
    }
    if (!command) {
        prTextBufferAppend(out, line);
        return;
    }
    // The words to keep in the log: the tag, the command name, and AUTHENTICATE's mechanism.
    size_t tag = prStringFindByte(line, ' ');
    PrStringView rest = tag < line.size ? prStringFrom(line, tag + 1) : PrStringView("");
    PrStringView name = prStringHead(rest, prStringFindByte(rest, ' '));
    uint32_t kept = 0;
    if (prAsciiEqualsFold(name, "LOGIN"))
        kept = 2;
    else if (prAsciiEqualsFold(name, "AUTHENTICATE"))
        kept = 3;
    if (kept == 0) {
        prTextBufferAppend(out, line);
        return;
    }
    redaction->signingIn = true;
    redaction->tagSize = 0;
    if (tag <= kPrImapRedactionTag) {
        prMemCopy(redaction->tag, line.data, tag);
        redaction->tagSize = uint8_t(tag);
    }
    // Find the end of the kept words, which are separated by single spaces.
    size_t end = 0;
    for (uint32_t i = 0; i < kept && end < line.size; ++i) {
        size_t start = i == 0 ? 0 : end + 1;
        end = start + prStringFindByte(prStringFrom(line, start), ' ');
    }
    prTextBufferAppend(out, prStringHead(line, end));
    if (end < line.size)
        prTextBufferAppend(out, " <sign-in left out>");
}

void prImapRedactServerLine(PrImapRedaction* redaction, PrStringView line) {
    // The server asks for the synchronizing literal that the client announced, or completes the command without it.
    if (prStringStartsWith(line, "+")) {
        redaction->literal += redaction->announced;
        redaction->announced = 0;
    } else if (!prStringStartsWith(line, "*")) {
        redaction->announced = 0;
    }
    // Continuations and untagged responses may come during the sign-in.
    if (!redaction->signingIn || prStringStartsWith(line, "+") || prStringStartsWith(line, "*"))
        return;
    PrStringView tag = prStringHead(line, prStringFindByte(line, ' '));
    if (redaction->tagSize == 0 || tag == PrStringView(redaction->tag, redaction->tagSize))
        redaction->signingIn = false;
}
