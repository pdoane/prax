// SMTP submission clients (RFC 6409 and RFC 5321): a connection to a mail submission server, over which a client
// identifies itself, signs in, and sends messages to their recipients.
//
// A client runs over a stream that is already connected and secured, and takes ownership of it. The stream is either a
// TLS session to port 465 (RFC 8314), or a session to port 587 that ran STARTTLS (RFC 3207) in its prelude
// (pr/smtp_starttls.h). The client sends EHLO after the server's greeting, or immediately after STARTTLS. It then runs
// one request at a time: signing in, sending a message, or quitting. A request made while another is running waits for
// it. The client calls back with the outcome of each request that ends while the connection is open, and once when the
// connection closes, which ends every request that has not ended, with no outcome of its own. The client and its
// callbacks run on the network's loop. A callback may make requests and may destroy the client.
//
// rfc5321 - https://www.rfc-editor.org/rfc/rfc5321
// rfc6409 - https://www.rfc-editor.org/rfc/rfc6409
// rfc4954 - https://www.rfc-editor.org/rfc/rfc4954
// rfc2034 - https://www.rfc-editor.org/rfc/rfc2034

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/net.h"
#include "pr/sasl.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A connection to an SMTP server.
typedef struct PrSmtpClient PrSmtpClient;

// A reply from the server (RFC 5321 section 4.2): its code, its enhanced status code if the server gives one (RFC
// 3463), and its text. The lines of a multiline reply are joined by line feeds.
typedef struct PrSmtpReply {
    uint16_t code;                  // such as 250, or zero if no reply came or the client refused the request
    uint16_t enhancedClass;         // the class of an enhanced code, such as the 5 of 5.7.8, or zero if none
    uint16_t enhancedSubject;
    uint16_t enhancedDetail;
    PrStringView text;
} PrSmtpReply;

// The kinds of client event.
enum {
    PrSmtpEventKind_Ready,          // the server greeted the client and answered EHLO; requests can run
    PrSmtpEventKind_Done,           // a request succeeded; `reply` is the server's last reply
    PrSmtpEventKind_Failed,         // a request failed; `reply` is the reply that refused it
    PrSmtpEventKind_Closed,         // the connection closed for the reason in `error`, and `reply` is the server's
                                    // refusal of the greeting or EHLO, or its 421 between commands, if that closed it;
                                    // the client sends nothing more
};
typedef uint8_t PrSmtpEventKind;

// An event of a client. Its views are valid only during the callback.
typedef struct PrSmtpEvent {
    PrSmtpEventKind kind;
    uint32_t request;               // for Done and Failed, the number that the request's function returned
    PrSmtpReply reply;

    // The recipient that the server refused, if a message failed at a recipient, and otherwise the null view.
    PrStringView recipient;

    // Why the connection closed: None if the server closed it after QUIT, Protocol if the server sent something that
    // does not parse or refused the greeting, and otherwise the stream's error.
    PrNetError error;

    // For Closed: the client sent the body of a message, to which no reply came, so the server may have taken it.
    // Closed without it, a message that the close ended did not reach the server whole, which took none of it.
    bool bodySent;
} PrSmtpEvent;

// Called on the network's loop with each event of `client`.
typedef void (*PrSmtpClientFn)(void* PR_NULLABLE context, PrSmtpClient* client, const PrSmtpEvent* event);

// The connection that a client runs over, and how it identifies itself.
typedef struct PrSmtpClientDesc {
    PrNet* net;                     // whose loop runs the stream, and times the server's replies
    PrNetStream* stream;            // connected and secured; the client takes ownership
    PrStringView domain;            // the host name that the client gives in EHLO, which the client copies
                                    // (prSmtpHelloDomain)
    PrSmtpClientFn event;
    void* PR_NULLABLE context;

    // The server already sent its greeting before TLS started, as happens with STARTTLS, and will not send another. The
    // client sends EHLO immediately (RFC 3207 section 4.2).
    bool greeted;

    // The longest, in milliseconds, that the server may stay silent while the client waits for its reply, once what the
    // client wrote has gone out; or zero for the timeouts of RFC 5321 section 4.5.3.2, which give the server minutes,
    // and ten minutes to accept a message. A client that waits longer closes with TimedOut.
    double timeout;
} PrSmtpClientDesc;

// Creates a client over the stream in `desc`. The client waits for the server's greeting and answers it with EHLO. If
// the server has already greeted the connection, the client sends EHLO immediately.
PrSmtpClient* prSmtpClientCreate(const PrSmtpClientDesc* desc);

// Destroys the client and its stream immediately, without waiting for pending requests. The callback is not called
// again.
void prSmtpClientDestroy(PrSmtpClient* PR_NULLABLE client);

// Returns true if the server's EHLO reply listed the extension `name`, such as "PIPELINING" or "AUTH", matched without
// regard to ASCII case. Returns false before Ready.
bool prSmtpClientHasExtension(const PrSmtpClient* client, PrStringView name);

// Returns the arguments that the server's EHLO reply gave for the extension `name`, such as "SCRAM-SHA-256 PLAIN" for
// AUTH, or the null view if the reply did not list it. The view remains valid until the client is destroyed.
PrStringView prSmtpClientExtension(const PrSmtpClient* client, PrStringView name);

// Signs in with `sasl` using AUTH (RFC 4954), sending its first message as the initial response. The request fails if
// the server refuses it, or if the mechanism did not verify the server (prSaslClientFinish). `sasl` must outlive the
// request. Returns the request's number.
uint32_t prSmtpClientAuthenticate(PrSmtpClient* client, PrSaslClient* sasl, PrSaslMechanism mechanism);

// A message to send and its envelope.
typedef struct PrSmtpMessage {
    PrStringView from;                      // the envelope sender, an address without angle brackets
    const PrStringView* recipients;         // the envelope recipients, including any Bcc recipients
    uint32_t recipientCount;                // at least one
    PrByteView bytes;                       // the message, with lines that end in CRLF
} PrSmtpMessage;

// Returns true if `address` can be written into a command of the envelope: it has no control characters and no angle
// brackets, which would end the address or the command. The server judges the rest of its syntax.
bool prSmtpAddressIsValid(PrStringView address);

// Returns what a client gives in EHLO for `domain` (RFC 5321 section 4.1.1.1): `domain` itself if it is a domain of
// letters, digits, hyphens and dots, or an address literal in brackets, and otherwise the address literal of the
// loopback address, so that no host name that a caller passes can end the command or add another.
PrStringView prSmtpHelloDomain(PrStringView domain);

// Sends `message` with MAIL, one RCPT per recipient, and DATA. Lines that start with a dot are dot-stuffed (RFC 5321
// section 4.5.2). MAIL includes the message's SIZE if the server supports it, declares an 8-bit message with
// BODY=8BITMIME (RFC 6152), and requests SMTPUTF8 for an address that is not ASCII, or for an 8-bit message where the
// server supports it (RFC 6531). The request fails at the first reply that refuses it; if that was a RCPT, the event
// names the recipient. Where the server lacks SMTPUTF8 for an address that is not ASCII, or both extensions for an
// 8-bit message, the client sends NOOP in place of MAIL, and the request fails at its reply with a code of zero. The
// client copies what it sends. Returns the request's number, or zero without sending anything if the sender or a
// recipient is not valid (prSmtpAddressIsValid), or a recipient is empty.
uint32_t prSmtpClientSend(PrSmtpClient* client, const PrSmtpMessage* message);

// Sends QUIT, after which the server closes the connection. Returns the request's number.
uint32_t prSmtpClientQuit(PrSmtpClient* client);

// ---------------------------------------------------------------------------------------------------------------------
// Redaction
//
// Removing credentials from a log of a connection's lines, so that the log can be shared to diagnose a connection that
// fails. AUTH keeps only its name and its mechanism. The lines that the client sends after it are removed until the
// last line of a reply other than a continuation (334). The lines of a message that the client sends after the server's
// 354 are never taken for a command.

// Whether a connection is signing in, as tracked from its lines. Zero-initialize it for a new connection.
typedef struct PrSmtpRedaction {
    bool signingIn;
    bool data;                      // the client is sending a message's lines, until its lone dot
} PrSmtpRedaction;

// Appends the redacted form of `line`, which the client sent without its line break, to `out`.
void prSmtpRedactClientLine(PrSmtpRedaction* redaction, PrStringView line, PrTextBuffer* out);

// Takes `line`, which the server sent without its line break. The last line of a reply other than a continuation ends a
// sign-in.
void prSmtpRedactServerLine(PrSmtpRedaction* redaction, PrStringView line);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
