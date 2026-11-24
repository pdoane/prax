#include "pr/render_pathtrace.h"

int prTestRenderPathtraceCApi(void);

// The public header compiled as C. Checks the descriptions a caller fills in.
int prTestRenderPathtraceCApi(void) {
    PrRenderPathtraceDesc desc = prRenderPathtraceDescDefault();
    PrRenderPathtraceViewDesc view = prRenderPathtraceViewDescDefault();
    view.sampleLimit = 64;
    prRenderPathtraceDestroy(NULL);
    prRenderViewDestroy(NULL);
    return desc.viewCount != 0 || desc.maxBounces != 16 || view.samples != 1 || view.frame != NULL;
}
