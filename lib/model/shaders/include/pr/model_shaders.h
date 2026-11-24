// The shader set of lib/model's materials: every material type that the formats' sources draw with, and the passes of
// each of the library's frame renderers and of a probe volume compiled with it. A program that loads assets of any
// format creates its renderer with this set, and needs to know nothing of the types that a format's materials use. It
// holds the library's own types and OpenPBR's, which MaterialX materials draw with (pr/render_material_openpbr.slang).
// A program that adds material types of its own builds a set of its own instead (pr_render_shaders).

#pragma once

#include "pr/base.h"
#include "pr/render_forward.h"
#include "pr/render_gbuffer.h"
#include "pr/render_pathtrace.h"
#include "pr/render_probes.h"
#include "pr/render_shaders.h"
#include "pr/render_visbuffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Returns the shader set, which a renderer is created with (PrRenderOptions::shaders).
const PrRenderShaderSet* prModelShaderSet(void);

// Return the passes of the forward, visibility-buffer and deferred renderers compiled with the set, which each frame
// renderer is created with. The deferred renderer's are those of its default G-buffer.
const PrRenderForwardShaders* prModelForwardShaders(void);
const PrRenderVisbufferShaders* prModelVisbufferShaders(void);
const PrRenderGbufferShaders* prModelGbufferShaders(void);
const PrRenderPathtraceShaders* prModelPathtraceShaders(void);

// Returns a probe volume's trace compiled with the set, which a probe volume of a renderer of the set is created with
// (prRenderProbeVolumeCreate).
const PrRenderProbeShaders* prModelProbeShaders(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
