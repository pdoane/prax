// The backend of a kind of content (pr/render_content.h): what a content implements. A content's object derives from
// PrRenderContent, its frame state from PrRenderContentFrame and its view state from PrRenderContentView, the last two
// in the graph's memory, and the content reaches them with a static_cast. The interface keeps no state of its own. Only
// the code of a kind of content includes it. A content that declares no resource for a pass, or casts no shadow, leaves
// useFn or boundsFn null.

#pragma once

#include "pr/render_content.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A content: how it is freed, and how it prepares a frame. A kind of content's constructor makes it, as
// prRenderMeshContentCreate does.
struct PrRenderContent {
    void (*destroyFn)(PrRenderContent* content);
    PrRenderContentFrame* PR_NONNULL (*PR_NONNULL prepareFn)(PrRenderContent* content, PrGpuGraph* graph,
        const PrRenderArea* PR_NULLABLE areas, uint32_t areaCount);
};

// A content's state for a frame: how it selects a view's draws, and the bounds of what it casts shadows from.
struct PrRenderContentFrame {
    PrRenderContentView* PR_NONNULL (*PR_NONNULL selectFn)(PrRenderContentFrame* frame, PrGpuGraph* graph,
        const PrRenderContentViewDesc* desc, PrRenderContentViewInfo* info);
    void (*PR_NULLABLE boundsFn)(PrRenderContentFrame* frame, const PrMatrix4* toLight, PrRenderShadowBounds* bounds);
};

// A content's state for one view: what a pass of the view reads of it, and how it issues the pass's draws.
struct PrRenderContentView {
    void (*PR_NULLABLE useFn)(PrRenderContentView* view, PrGpuGraph* graph, PrGpuGraphPass pass);
    void (*drawFn)(PrRenderContentView* view, const PrRenderDrawPass* pass);
};

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
