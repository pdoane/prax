// TLS sessions: streams secured by TLS (rfc 8446, rfc 5246), with the peer's certificate verified by the backend.
//
// A session is a stream of its network (pr/net.h), and follows its contract: its callbacks run on the network's loop,
// and it is used there.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/net.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A source of TLS sessions over a network. Each backend provides its own constructor.
typedef struct PrTls PrTls;

// A TLS session, which is a stream. Its stream delivers Open once the handshake completes and the certificate is
// verified, and End for the peer's close_notify. prNetStreamFinish sends the session's own close_notify if the backend
// can end its sending side alone.
typedef struct PrTlsSession PrTlsSession;

// The versions of TLS that a session negotiates. Nothing older than TLS 1.2 is negotiated.
enum {
    PrTlsVersion_None,          // not negotiated yet
    PrTlsVersion_Tls12,
    PrTlsVersion_Tls13,
};
typedef uint8_t PrTlsVersion;

// Why a session failed, beyond the PrNetError_Protocol that its stream reports.
enum {
    PrTlsFailure_None,
    PrTlsFailure_Untrusted,     // the certificate chain does not end in a trusted root
    PrTlsFailure_Expired,       // a certificate of the chain is outside its validity
    PrTlsFailure_NameMismatch,  // the certificate does not name the server
    PrTlsFailure_Handshake,     // the handshake failed in another way, such as no protocol version in common
    PrTlsFailure_Truncated,     // the transport ended without the peer's close_notify
    PrTlsFailure_Protocol,      // the peer sent a record that is malformed or not allowed, or an alert
    PrTlsFailure_Prelude,       // the plaintext exchange before TLS failed, or the connection closed during it
};
typedef uint8_t PrTlsFailure;

// What the session does after a prelude step.
enum {
    PrTlsPreludeStep_More,          // the exchange continues: wait for more bytes from the peer
    PrTlsPreludeStep_Secure,        // the exchange is complete: start TLS
    PrTlsPreludeStep_Refused,       // the exchange failed: fail the session
};
typedef uint8_t PrTlsPreludeStep;

// A prelude: a plaintext exchange that a session runs over its connection before starting TLS, as STARTTLS does (RFC
// 3207, RFC 9051 section 6.2.1). The session calls `step` once with no bytes after prTlsConnect returns, before any
// bytes arrive, and then with each chunk of bytes that arrives. The step appends any bytes to send to `send`, and
// returns what the session does next. After Secure, the session starts TLS with the bytes that arrive next. A step
// whose chunk holds bytes after those that complete the exchange returns Refused, not Secure, because they may be
// plaintext injected before TLS (RFC 3207 section 5); the TLS handshake fails on any that arrive later. The calls are
// serialized but may run on a backend thread rather than the network's loop, so the step must touch nothing but
// `context`. The session owns `context` from prTlsConnect on, and calls `release`, if it is not null, after its last
// call to `step`, which may be after the session is destroyed. A prelude without a step is none, and prTlsConnect
// releases its context at once.
typedef struct PrTlsPrelude {
    PrTlsPreludeStep (*PR_NULLABLE step)(void* PR_NULLABLE context, PrByteView received, PrTextBuffer* send);
    void (*PR_NULLABLE release)(void* PR_NULLABLE context);
    void* PR_NULLABLE context;
} PrTlsPrelude;

// What a session connects to and trusts.
typedef struct PrTlsSessionDesc {
    // The stream that the session runs over, which the session takes over once it is made and destroys with itself. If
    // null, the session connects to `host` and `port` itself. A stream may hold bytes that arrived before it is given,
    // which the session reads, but must not have ended, since no event would say so again.
    PrNetStream* PR_NULLABLE transport;
    PrStringView host;
    uint16_t port;

    // The name that the server's certificate must name: a domain name, which is also sent as the server name (rfc
    // 6066), or an IP address. The null view means `host`.
    PrStringView serverName;

    // The application protocols that the session offers (rfc 7301), in order of preference, such as "http/1.1".
    const PrStringView* PR_NULLABLE protocols;
    uint32_t protocolCount;

    // DER certificates that the session trusts as roots, in addition to the platform's.
    const PrByteView* PR_NULLABLE anchors;
    uint32_t anchorCount;

    // The plaintext exchange to run before TLS. A null step starts TLS immediately. If the exchange fails, the session
    // fails with Prelude.
    PrTlsPrelude prelude;

    // Called with the session's events, with its context. The stream that the callback receives is the session's
    // (prTlsSessionAsStream).
    PrNetStreamFn PR_NULLABLE event;
    void* PR_NULLABLE context;
} PrTlsSessionDesc;

// What a session negotiated, and why it failed.
typedef struct PrTlsSessionInfo {
    PrTlsVersion version;
    PrTlsFailure failure;

    // The application protocol that the server chose, or the null view. It is valid while the session lives.
    PrStringView protocol;
} PrTlsSessionInfo;

// Returns the session's stream, which is the same object.
PR_HANDLE_UPCAST(TlsSession, NetStream, Stream)

// Frees the source. Its sessions must be destroyed first. Called from a thread other than the network's loop, before
// the network is destroyed.
void prTlsDestroy(PrTls* PR_NULLABLE tls);

// Starts a session as `desc` describes it, and writes it to `*out`. A transport must belong to the source's network.
// Returns NotSupported if the backend cannot run over a transport that it is given, or cannot connect without one, and
// InvalidData for a host or server name that is not a domain name or an address, or an anchor that is not a DER
// certificate. On failure, `*out` is null, and the transport stays the caller's.
PrStatus prTlsConnect(PrTls* tls, const PrTlsSessionDesc* desc, PrTlsSession* PR_NULLABLE* PR_NONNULL out);

// Returns what the session negotiated so far, and why it failed.
PrTlsSessionInfo prTlsSessionInfo(const PrTlsSession* session);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
