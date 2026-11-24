// The forward renderer's uniforms and slots, which C++ fills and binds and the renderer's shaders read. C++ and Slang
// compile this file and read the structure as it is written here (pr/render_records.h). A draw's push data is its
// content's (PrRenderDrawPush).

#pragma once

#include "pr/render_probe_records.h"
#include "pr/render_records.h"

// The slots of the forward renderer's pipelines on a device without bindless: the surfaces, the masked depth and the
// background. Each pipeline numbers each kind densely from zero. The surfaces and the masked depth declare every slot
// below, and the background the Buffer slots and the environment.
//
// A content binds the scene's records and the material's textures (PrRenderContentSlots). The renderer binds the
// materials' buffer, the lights, the shadow map, the environment and the tables.
//
// The material has 9 Texture slots. A pass's Vulkan push set holds 31 descriptors beside its uniform buffer on most
// devices (pr/gpu_vulkan.h), and the 6 Buffer slots take 6 of them. A Texture slot takes 2, so the pass has 12 Texture
// slots, and the material has those that the shadow map, the environment and the tables leave.

// The Buffer slots: the scene's records, the materials, the light set and its clusters.
#define PR_RENDER_SLOT_INSTANCES 0
#define PR_RENDER_SLOT_DRAWS 1
#define PR_RENDER_SLOT_PARTS 2
#define PR_RENDER_SLOT_MATERIALS 3
#define PR_RENDER_SLOT_LIGHTS 4
#define PR_RENDER_SLOT_LIGHT_CLUSTERS 5

// The Texture slots: the environment, the shadow map, the tables and the material's textures, with their count.
#define PR_RENDER_SLOT_ENVIRONMENT 0
#define PR_RENDER_SLOT_SHADOW_MAP 1
#define PR_RENDER_SLOT_TABLES 2
#define PR_RENDER_SLOT_MATERIAL_TEXTURES 9
#define PR_RENDER_SLOT_MATERIAL_TEXTURE_0 3
#define PR_RENDER_SLOT_MATERIAL_TEXTURE_1 4
#define PR_RENDER_SLOT_MATERIAL_TEXTURE_2 5
#define PR_RENDER_SLOT_MATERIAL_TEXTURE_3 6
#define PR_RENDER_SLOT_MATERIAL_TEXTURE_4 7
#define PR_RENDER_SLOT_MATERIAL_TEXTURE_5 8
#define PR_RENDER_SLOT_MATERIAL_TEXTURE_6 9
#define PR_RENDER_SLOT_MATERIAL_TEXTURE_7 10
#define PR_RENDER_SLOT_MATERIAL_TEXTURE_8 11

#if defined(__cplusplus)
PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {
#endif

// The uniforms of every draw of one pass of a view. A device with bindless reads the resources by the handles here, and
// any other device reads them from slots.
struct RenderForwardUniforms {
    PrRenderCameraRecord camera;            // the camera of the view, or an exposure of 1 for the shadow's
    PrRenderShadowRecord shadow;            // the light's view, which the shadow's map is drawn in
    PrRenderEnvironmentRecord environment;
    PrRenderBehindRecord behind;
    PrRenderProbeRecord probes;             // the frame's probe volume, or a record of none

    uint32_t materials;                     // the buffer of the renderer's materials' records
    uint32_t tables;                        // the texture that holds the tables of the shader set
    uint32_t view;                          // the view that the pass draws: kPrRenderViewCamera or kPrRenderViewLight
    float time;                             // the frame's time, in seconds

    PrRenderClusterRecord clusters;         // the view's light set and its clusters

    uint32_t probeView;                     // what the probes' spheres show (kRenderForwardProbeViewIrradiance)
    float probeRadius;                      // of the probes' spheres, in the world
    uint32_t _pad0;
    uint32_t _pad1;
};

// What the probes' spheres show (PrRenderForwardProbeView).
PR_RENDER_CONSTANT(kRenderForwardProbeViewNone, 0)
PR_RENDER_CONSTANT(kRenderForwardProbeViewIrradiance, 1)
PR_RENDER_CONSTANT(kRenderForwardProbeViewKinds, 2)
PR_RENDER_CONSTANT(kRenderForwardProbeViewOffsets, 3)
PR_RENDER_CONSTANT(kRenderForwardProbeViewResiduals, 4)

#if defined(__cplusplus)
} // namespace pr_impl

PR_ASSUME_NONNULL_END
#endif
