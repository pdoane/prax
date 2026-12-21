// The constructor of a renderer for an executor.

#include "pr/draw_renderer_backend.h"

#include "draw/src/draw_renderer.h"

using namespace pr_impl;

PrStatus prDrawRendererCreate(PrDrawExecutor* executor, const PrDrawRendererOptions* PR_NULLABLE options,
        PrDrawRenderer* PR_NULLABLE* PR_NONNULL out) {
    PrDrawRendererOptions resolved = options != nullptr ? *options : prDrawRendererOptionsDefault();
    *out = static_cast<PrDrawRenderer*>(drawRendererCreate(executor, resolved));
    return PrStatus_Ok;
}
