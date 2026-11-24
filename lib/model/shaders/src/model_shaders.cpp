// The shader set of lib/model's materials, and the frame renderers' passes compiled with it.

#include "pr/model_shaders.h"

#include "render_forward_shaders/ModelLibraryForwardShaders.h"
#include "render_gbuffer_shaders/ModelLibraryGbufferShaders.h"
#include "render_pathtrace_shaders/ModelLibraryPathtraceShaders.h"
#include "render_shaders/ModelLibraryProbeShaders.h"
#include "render_shaders/ModelLibraryShaders.h"
#include "render_visbuffer_shaders/ModelLibraryVisbufferShaders.h"

const PrRenderShaderSet* prModelShaderSet(void) {
    return modelLibraryShaderSet();
}

const PrRenderForwardShaders* prModelForwardShaders(void) {
    return modelLibraryForwardShaders();
}

const PrRenderVisbufferShaders* prModelVisbufferShaders(void) {
    return modelLibraryVisbufferShaders();
}

const PrRenderGbufferShaders* prModelGbufferShaders(void) {
    return modelLibraryGbufferShaders();
}

const PrRenderPathtraceShaders* prModelPathtraceShaders(void) {
    return modelLibraryPathtraceShaders();
}

const PrRenderProbeShaders* prModelProbeShaders(void) {
    return modelLibraryProbeShaders();
}
