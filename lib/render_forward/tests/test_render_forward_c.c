#include "pr/render_forward.h"

int prTestRenderForwardCApi(void);

// The public header compiled as C. Checks the descriptions a caller fills in.
int prTestRenderForwardCApi(void) {
    PrRenderForwardDesc options = prRenderForwardDescDefault();
    PrRenderForwardViewDesc view = prRenderForwardViewDescDefault();
    view.extent = (PrUVec2){64, 32};
    PrRenderForwardViewTextures textures = {.color = {0}};
    prRenderForwardDestroy(NULL);
    return options.shadowMapSize != 2048 || view.samples != 4 || view.extent.x != 64 || textures.color.id != 0;
}
