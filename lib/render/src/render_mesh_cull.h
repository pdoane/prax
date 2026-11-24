// The uniforms and the slots of the mesh content's cull (render_mesh_cull.slang), which C++ fills and binds. C++ and
// Slang compile this file and read the structure as it is written here (pr/render_records.h).

#pragma once

#include "pr/render_records.h"

// The cull's slots on a device without bindless. The Buffer slots are those of the scene's records
// (pr/render_scene.slang), of which the cull reads all but the materials. The RwBuffer slot is the indirect arguments
// that it writes.
#define PR_RENDER_SLOT_INSTANCES 0
#define PR_RENDER_SLOT_DRAWS 1
#define PR_RENDER_SLOT_PARTS 2
#define PR_RENDER_SLOT_MATERIALS 3
#define RENDER_MESH_CULL_SLOT_ARGUMENTS 0

#if defined(__cplusplus)
PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {
#endif

// What a view's cull reads: the scene's records, the view, the visibility bits of the instances that it sees, and the
// buffer of indirect arguments that it writes, one for each of the scene's draws. A view of `casters` has no blended
// draw. A device without bindless reads the records and writes the arguments through slots.
struct RenderMeshCullUniforms {
    PrRenderSceneRecord scene;
    PrRenderViewRecord view;
    uint32_t mask;
    uint32_t drawCount;
    uint32_t arguments;
    uint32_t casters;
};

#if defined(__cplusplus)
} // namespace pr_impl

PR_ASSUME_NONNULL_END
#endif
