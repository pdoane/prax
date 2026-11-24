#include "pr/render_visbuffer.h"

int prTestRenderVisbufferCApi(void);

// The public header compiled as C. Checks the descriptions a caller fills in.
int prTestRenderVisbufferCApi(void) {
    PrRenderVisbufferDesc options = prRenderVisbufferDescDefault();
    PrRenderVisbufferViewDesc view = prRenderVisbufferViewDescDefault();
    view.extent = (PrUVec2){64, 32};
    PrRenderVisbufferViewTextures textures = {.color = {0}};
    prRenderVisbufferDestroy(NULL);
    return options.shadowMapSize != 2048 || !view.shadows || view.extent.x != 64 || textures.color.id != 0;
}
