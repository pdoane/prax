// What a renderer's creation, its destruction and its frames ask of the environments (pr/render_environment.h).

#pragma once

#include "pr/base.h"
#include "pr/status.h"
#include "pr/vec.h"

#include "render/src/render.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns the direction, not of unit length, through a point of a face of a cube. `u` and `v` run from -1 to 1 along
// the face's columns and rows, as lib/gpu lays out a cube's faces.
PrVec3 renderEnvironmentFaceDirection(uint32_t face, float u, float v);

// Makes what environments are made and read with: the black cube, the sampler and the pipelines that fill a cube's
// levels. Called when a renderer is created, once its shader libraries are made.
PrStatus renderEnvironmentObjectsCreate(Render* render);

// Frees what renderEnvironmentObjectsCreate made.
void renderEnvironmentObjectsDestroy(Render* render);

// Releases what an environment's state holds on the device.
void renderEnvironmentStateRelease(Render* render, RenderEnvironmentState* state);

// Returns a scene's environment as a frame renderer reads it (prRenderSceneFrameEnvironment). Called on the frame
// thread.
PrRenderFrameEnvironment renderEnvironmentInfo(const Render* render, const PrRenderSceneEnvironment& environment,
    PrRenderEnvironmentPart part);

// Returns true if `generation` is the generation of the environment's latest load, whose light the frame applies.
bool renderEnvironmentLoadIsCurrent(Render* render, uint32_t id, uint32_t generation);

// Blocks until no read of an environment's source is in flight. Called when a renderer is destroyed.
void renderEnvironmentReadsWait(Render* render);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
