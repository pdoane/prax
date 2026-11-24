// The slots of lib/render's refit of a ray scene in buffers (render_ray_refit.slang) on a device without bindless,
// which C++ binds at and Slang declares at. C++ and Slang both compile this file.

#pragma once

// Buffer slots: the mesh's indices.
#define RENDER_RAY_REFIT_SLOT_INDICES 0

// RwBuffer slots: the scene in buffers, and the scene's deformed geometry.
#define RENDER_RAY_REFIT_SLOT_DATA 0
#define RENDER_RAY_REFIT_SLOT_VERTICES 1
