#include "pr/render_trace.h"

int prTestRenderTraceCApi(void);

// The public header compiled as C. Checks the descriptions a caller fills in.
int prTestRenderTraceCApi(void) {
    PrRenderTraceDesc desc = prRenderTraceDescDefault();
    PrRenderTraceViewDesc view = prRenderTraceViewDescDefault();
    view.extent = (PrUVec2){64, 32};
    prRenderTraceDestroy(NULL);
    return desc.viewCount != 0 || view.mode != PrRenderTraceMode_Shade || view.extent.x != 64 || view.samples != 4;
}
