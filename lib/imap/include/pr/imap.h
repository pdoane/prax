// IMAP clients (RFC 9051): a connection to an IMAP4rev2 server, the commands that a client sends, and the server's
// responses.
//
// A client runs over a stream that is already connected and secured, such as a TLS session to port 993, and takes
// ownership of it. It tags each command and sends it immediately, so commands are pipelined. Strings are written as
// quoted strings or as literals, and literals are non-synchronizing if the server supports it (RFC 7888). The client
// calls back with each untagged response, with the completion of each command that completes while the connection is
// open, and once when the connection closes, which ends every command that has not completed, with no completion of its
// own. The client and its callbacks run on the network's loop. A callback may send commands and may destroy the client.
//
// rfc9051 - https://www.rfc-editor.org/rfc/rfc9051
// rfc7888 - https://www.rfc-editor.org/rfc/rfc7888
// rfc2177 - https://www.rfc-editor.org/rfc/rfc2177

#pragma once

#include "pr/base.h"
#include "pr/imap_response.h"
#include "pr/net.h"
#include "pr/sasl.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A connection to an IMAP server.
typedef struct PrImapClient PrImapClient;

// The kinds of client event.
enum {
    PrImapEventKind_Response,       // an untagged response in `response`, including the greeting
    PrImapEventKind_Completed,      // a command completed with the tagged status in `result`
    PrImapEventKind_Closed,         // the connection closed for the reason in `error`; the client sends nothing more
};
typedef uint8_t PrImapEventKind;

// An event of a client. Its views are valid only during the callback.
typedef struct PrImapEvent {
    PrImapEventKind kind;
    const PrImapResponse* PR_NULLABLE response;
    uint32_t command;               // the number that prImapClientSend returned for the command
    PrImapStatusResponse result;

    // Why the connection closed: None if the server closed it after BYE or the client after LOGOUT, Protocol if the
    // server sent something that does not parse, and otherwise the stream's error.
    PrNetError error;
} PrImapEvent;

// Called on the network's loop with each event of `client`.
typedef void (*PrImapClientFn)(void* PR_NULLABLE context, PrImapClient* client, const PrImapEvent* event);

// The connection that a client runs over.
typedef struct PrImapClientDesc {
    PrNet* net;                     // whose loop runs the stream, and times the server's answers
    PrNetStream* stream;            // connected and secured; the client takes ownership
    PrImapClientFn event;
    void* PR_NULLABLE context;

    // The longest, in seconds, that the server may stay silent while the client waits on it: for the greeting, and for
    // the rest of each command in flight, other than an IDLE that the client has not ended; or zero for 60. A client
    // that waits longer closes with TimedOut. Bytes that arrive start the wait again, so a large response may take
    // longer as a whole.
    double timeout;
} PrImapClientDesc;

// Creates a client over the stream in `desc`, which waits for the server's greeting. The greeting arrives as an
// untagged status response: OK if the client must authenticate, PREAUTH if it already is, or BYE, after which the
// connection closes.
PrImapClient* prImapClientCreate(const PrImapClientDesc* desc);

// Destroys the client and its stream immediately, without waiting for pending commands. The callback is not called
// again.
void prImapClientDestroy(PrImapClient* PR_NULLABLE client);

// Returns true if the server announced the capability `name`, matched without regard to ASCII case. The server
// announces capabilities in its greeting, in CAPABILITY responses and in CAPABILITY response codes, and each
// announcement replaces the previous one.
bool prImapClientHasCapability(const PrImapClient* client, PrStringView name);

// ---------------------------------------------------------------------------------------------------------------------
// Commands

// Starts a command named `name`, such as "SELECT" or "UID FETCH". The calls that follow add its arguments, and
// prImapClientSend sends it. Only one command is built at a time.
void prImapClientBegin(PrImapClient* client, PrStringView name);

// Adds an argument exactly as given, such as a sequence set, a flag or a fetch item, preceded by a space.
void prImapClientAtom(PrImapClient* client, PrStringView text);

// Adds a number.
void prImapClientNumber(PrImapClient* client, uint64_t number);

// Adds a string, such as a mailbox name or the text of a search key. A short string on one line is written quoted, and
// any other string as a literal.
void prImapClientString(PrImapClient* client, PrStringView text);

// Starts and ends a parenthesized list of the arguments added between the two calls.
void prImapClientListBegin(PrImapClient* client);
void prImapClientListEnd(PrImapClient* client);

// Sends the command and returns its number, which identifies its completion event.
uint32_t prImapClientSend(PrImapClient* client);

// Sends AUTHENTICATE with `sasl` and runs the exchange. The first message goes as an initial response if the server
// supports it (RFC 4959). The command completes with the server's status, except that OK becomes NO if the mechanism
// did not verify the server (prSaslClientFinish). `sasl` must outlive the command.
uint32_t prImapClientAuthenticate(PrImapClient* client, PrSaslClient* sasl, PrSaslMechanism mechanism);

// Sends LOGIN with `username` and `password` (RFC 9051 section 6.2.3), for a server that offers no SASL mechanism that
// the client knows. A server that announces LOGINDISABLED refuses the command.
uint32_t prImapClientLogin(PrImapClient* client, PrStringView username, PrStringView password);

// Sends IDLE (RFC 2177). The server then reports changes to the selected mailbox as they happen, until
// prImapClientIdleDone ends the IDLE and the command completes.
uint32_t prImapClientIdle(PrImapClient* client);

// Ends the first IDLE that is not ended yet: sends DONE once its continuation has arrived. Does nothing if every IDLE
// is ended, or none is queued.
void prImapClientIdleDone(PrImapClient* client);

// ---------------------------------------------------------------------------------------------------------------------
// Redaction
//
// Removing credentials from a log of a connection's lines, so that the log can be shared to diagnose a connection that
// fails. LOGIN keeps only its tag and its name. AUTHENTICATE keeps its tag, its name and its mechanism, and the lines
// that the client sends after it are removed until the server completes the command. The bytes of a literal that the
// client sends, such as a message that it appends, are never taken for a command: a synchronizing literal once the
// server asks for it, and a non-synchronizing one at once (RFC 7888).

// The longest tag of a sign-in that a redaction keeps. A sign-in with a longer tag ends on any completion.
enum { kPrImapRedactionTag = 32 };

// Whether a connection is signing in, and the tag of the command that signs in, as tracked from its lines.
// Zero-initialize it for a new connection.
typedef struct PrImapRedaction {
    bool signingIn;
    uint8_t tagSize;
    char tag[kPrImapRedactionTag];
    uint64_t literal;               // the bytes of a literal that the client is sending, still to come
    uint64_t announced;             // the size of a synchronizing literal that waits for the server to ask for it
} PrImapRedaction;

// Appends the redacted form of `line`, which the client sent with its line break, if it has one, to `out`, without the
// line break.
void prImapRedactClientLine(PrImapRedaction* redaction, PrStringView line, PrTextBuffer* out);

// Takes `line`, which the server sent without its line break. The completion of the command that signs in ends the
// sign-in.
void prImapRedactServerLine(PrImapRedaction* redaction, PrStringView line);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
