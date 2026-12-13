// TLS sessions: streams secured by TLS, with the peer's certificate verified by the backend.

#include "pr/tls.h"

#include "pr/assert.h"
#include "pr/tls_backend.h"

#include "tls/src/tls_prelude.h"

using namespace pr_impl;

void prTlsDestroy(PrTls* PR_NULLABLE tls) {
    if (tls != nullptr)
        tls->destroyFn(tls);
}

PrStatus prTlsConnect(PrTls* tls, const PrTlsSessionDesc* desc, PrTlsSession* PR_NULLABLE* PR_NONNULL out) {
    PR_ASSERT(desc->protocols != nullptr || desc->protocolCount == 0);
    PR_ASSERT(desc->anchors != nullptr || desc->anchorCount == 0);
    *out = nullptr;
    // A prelude without a step is none: its context is released now, and no backend sees it.
    PrTlsSessionDesc held = *desc;
    if (held.prelude.step == nullptr) {
        if (held.prelude.release != nullptr)
            held.prelude.release(held.prelude.context);
        held.prelude = PrTlsPrelude{};
    }
    desc = &held;
    // If the backend does not run preludes itself, run the prelude here, then start the backend over the same
    // connection.
    PrStatus status = PrStatus_Ok;
    if (desc->prelude.step != nullptr && !tls->runsPreludes)
        status = tlsPreludeConnect(tls, desc, out);
    else
        status = tls->connectFn(tls, desc, out);
    // If no session was created, nothing owns the prelude, so release it here.
    if (status != PrStatus_Ok && desc->prelude.release != nullptr)
        desc->prelude.release(desc->prelude.context);
    PR_ASSERT(status != PrStatus_Ok || *out != nullptr);
    return status;
}

PrTlsSessionInfo prTlsSessionInfo(const PrTlsSession* session) {
    return session->infoFn(session);
}
