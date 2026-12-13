// Preludes for backends that run over a given transport (pr/tls_backend.h). The session connects, runs the desc's
// prelude over the plaintext connection, then starts the backend over that connection, and stands in for the backend's
// session from then on.

#pragma once

#include "pr/tls_backend.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Starts a session on `tls` as `desc` describes, running its prelude, and writes the session to `*out`. Returns what
// prTlsConnect returns.
PrStatus tlsPreludeConnect(PrTls* tls, const PrTlsSessionDesc* desc, PrTlsSession* PR_NULLABLE* PR_NONNULL out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
