// Immersive sessions: pr/surface.h's dispatch to backends.

#include "pr/surface.h"

#include "pr/assert.h"
#include "pr/surface_backend.h"

void prSurfaceSessionDestroy(PrSurfaceSession* PR_NULLABLE session) {
    if (session != nullptr)
        session->destroyFn(session);
}

PrSurface prSurfaceSessionSurface(const PrSurfaceSession* session) {
    return session->surfaceFn(session);
}

PrSurfaceSessionState prSurfaceSessionState(const PrSurfaceSession* session) {
    return session->stateFn(session);
}

PrStatus prSurfaceSessionFrameBegin(PrSurfaceSession* session, PrSurfaceFrame* out) {
    PR_ASSERT(!session->inFrame);
    *out = PrSurfaceFrame{};
    PrStatus status = session->frameBeginFn(session, out);
    session->inFrame = status == PrStatus_Ok;
    if (status != PrStatus_Ok)
        *out = PrSurfaceFrame{};
    return status;
}

void prSurfaceSessionFrameEnd(PrSurfaceSession* session) {
    PR_ASSERT(session->inFrame);
    session->inFrame = false;
    session->frameEndFn(session);
}
