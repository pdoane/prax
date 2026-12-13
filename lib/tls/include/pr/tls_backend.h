// The interface that TLS backends implement. Callers use the functions of pr/tls.h, which call these. Only backends
// include this header.

#pragma once

#include "pr/base.h"
#include "pr/net_backend.h"
#include "pr/tls.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The functions of a session's backend, at the start of its state: the functions of its stream, and `infoFn`, which
// implements prTlsSessionInfo.
struct PrTlsSession {
    PrNetStream stream;
    PrTlsSessionInfo (*infoFn)(const PrTlsSession* session);
};

// The function table of a TLS backend, at the start of the backend's state. Each function implements the pr/tls.h
// function of the same name. A backend with `runsPreludes` runs a session's prelude itself. For a backend without it,
// which runs over a transport that it is given, prTlsConnect runs the prelude over the connection and then starts the
// backend's TLS over that connection, having checked first that the backend takes the session's settings (checkFn), so
// that settings that it refuses fail the call, as they do without a prelude, before anything is sent in plaintext.
struct PrTls {
    void (*destroyFn)(PrTls* tls);
    PrStatus (*connectFn)(PrTls* tls, const PrTlsSessionDesc* desc, PrTlsSession* PR_NULLABLE* PR_NONNULL out);
    PrNet* net;                     // the network whose streams the sessions are
    bool runsPreludes;

    // Returns the status that connectFn returns for the settings of `desc`, its server name, protocols and anchors,
    // without connecting. Null for a backend with `runsPreludes`.
    PrStatus (*PR_NULLABLE checkFn)(PrTls* tls, const PrTlsSessionDesc* desc);
};

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
