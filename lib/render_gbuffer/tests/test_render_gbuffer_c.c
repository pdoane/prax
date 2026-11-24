#include "pr/render_gbuffer.h"

int prTestRenderGbufferCApi(void);

// The public header compiled as C. Checks the descriptions a caller fills in.
int prTestRenderGbufferCApi(void) {
    PrRenderGbufferDesc options = prRenderGbufferDescDefault();
    PrRenderGbufferViewDesc view = prRenderGbufferViewDescDefault();
    view.extent = (PrUVec2){64, 32};
    view.show = PrRenderGbufferShow_Target;
    view.showTarget = 1;
    PrRenderGbufferViewTextures textures = {.color = {0}};
    prRenderGbufferDestroy(NULL);
    return options.shadowMapSize != 2048 || !view.shadows || view.extent.x != 64 || textures.color.id != 0 ||
        textures.targetCount != 0 || kPrRenderGbufferMaxTargets != kPrGpuMaxColorAttachments;
}
