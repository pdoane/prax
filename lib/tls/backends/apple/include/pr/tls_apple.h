// TLS sessions by Network.framework.

#pragma once

#include "pr/base.h"
#include "pr/tls.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a TLS provider on `net` that uses Network.framework. Network.framework resolves a session's host, connects
// over TCP and runs TLS as a single connection, so a session always makes its own connection and cannot run over a
// transport that it is given. A session's prelude runs in a framer between TCP and TLS, which starts TLS above itself
// once the prelude completes. Certificates are verified by the system's trust evaluation, against the system's roots
// and the session's anchors. Network.framework calls back on the provider's dispatch queue, which posts to `net`'s
// loop. `net` must outlive the provider.
//
// Network.framework's TLS has no half-close, so a session cannot finish (prNetStreamFinish); it sends close_notify when
// it is destroyed. Network.framework also reports a connection that closes without the peer's close_notify as a normal
// close, so a session delivers End where other backends fail with PrTlsFailure_Truncated.
PrTls* prTlsAppleCreate(PrNet* net);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
