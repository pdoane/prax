// TLS sessions: streams secured by TLS, with the peer's certificate verified by the backend.

#include "pr/tls.h"

#include "pr/assert.h"
#include "pr/tls_backend.h"

void prTlsDestroy(PrTls* PR_NULLABLE tls) {
    if (tls != nullptr)
        tls->destroyFn(tls);
}

PrStatus prTlsConnect(PrTls* tls, const PrTlsSessionDesc* desc, PrTlsSession* PR_NULLABLE* PR_NONNULL out) {
    PR_ASSERT(desc->protocols != nullptr || desc->protocolCount == 0);
    PR_ASSERT(desc->anchors != nullptr || desc->anchorCount == 0);
    *out = nullptr;
    PrStatus status = tls->connectFn(tls, desc, out);
    PR_ASSERT(status != PrStatus_Ok || *out != nullptr);
    return status;
}

PrTlsSessionInfo prTlsSessionInfo(const PrTlsSession* session) {
    return session->infoFn(session);
}
